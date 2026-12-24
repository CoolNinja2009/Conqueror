//! An exFAT volume for a disk with another sector size. All its data counts in clusters and bytes. Only the two boot regions count in
//! sectors: the program makes them again, and all other bytes stay at their places.
//!
//! That needs a volume whose areas are on whole sectors of the new size: clusters of 4096 bytes or more, the FAT and the cluster heap at
//! multiples of 4096 bytes, and 24 sectors of 4096 bytes before the FAT for the boot regions. Volumes without this are refused.
use std::io;
use std::sync::Arc;

use super::ids::exfat_checksum;
use crate::dev::{read_bytes, Dev};
use crate::fs::{u32le, u64le};
use crate::job::Fail;

/// The volume with new boot regions, at the start of the partition.
struct Converted {
    dev: Arc<dyn Dev>,
    boot: Vec<u8>,
}
impl Dev for Converted {
    fn size(&self) -> u64 {
        self.dev.size()
    }
    fn sector(&self) -> u32 {
        self.dev.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        self.dev.read_at(offset, buf)?;
        if let Some(over) = self.boot.get(usize::try_from(offset).unwrap_or(usize::MAX)..) {
            let n = over.len().min(buf.len());
            buf[..n].copy_from_slice(&over[..n]);
        }
        Ok(())
    }
}

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}

/// `dev`: the partition, already with the size of the new sector. `hidden`: its first sector on the new disk. None: the volume can't go
/// to a disk with sectors of `to` bytes.
pub fn convert(dev: Arc<dyn Dev>, to: u32, hidden: u64) -> Result<Option<Arc<dyn Dev>>, Fail> {
    let head = read_bytes(&*dev, 0, 512)?;
    let (shift, per) = (head[108], head[109]);
    if &head[3..11] != b"EXFAT   " || !(9..=12).contains(&shift) || u32::from(shift) + u32::from(per) > 25 || !to.is_power_of_two() || !(512..=4096).contains(&to) {
        return Ok(None);
    }
    let (old, new) = (1u64 << shift, u64::from(to));
    let new_shift = to.trailing_zeros() as u8;
    // clusters of less than one sector don't exist
    let Some(new_per) = (shift + per).checked_sub(new_shift) else { return Ok(None) };
    let region = read_bytes(&*dev, 0, 12 * old as usize)?;
    // a boot region that is damaged now must not get a good checksum
    let sum = exfat_checksum(&region[..11 * old as usize]).to_le_bytes();
    if region[11 * old as usize..].chunks_exact(4).any(|c| c != sum) {
        return Ok(None);
    }
    let volume = u64le(&head, 72).checked_mul(old);
    let [fat_at, fat_length, heap] = [80, 84, 88].map(|at| u64::from(u32le(&head, at)) * old);
    let clusters = u64::from(u32le(&head, 92));
    let fats = head[110];
    let data = clusters.checked_mul(old << per).and_then(|n| n.checked_add(heap));
    let (Some(volume), Some(data)) = (volume, data) else { return Ok(None) };
    let new_length = fat_length.div_ceil(new);
    // one FAT only: the second one of TexFAT has its place from the length of the first
    let fits = fats == 1 && fat_at % new == 0 && heap % new == 0 && fat_at >= 24 * new && fat_at + new_length * new <= heap && data <= volume / new * new;
    if !fits || (clusters + 2) * 4 > new_length * new {
        return Ok(None);
    }
    let fields = [fat_at / new, new_length, heap / new];
    if fields.iter().any(|v| *v > u64::from(u32::MAX)) {
        return Ok(None);
    }

    let sector = new as usize;
    let mut r = vec![0u8; 12 * sector];
    put(&mut r, 0, &region[..512]);
    put(&mut r, 64, &if u64le(&head, 64) == 0 { 0 } else { hidden }.to_le_bytes());
    put(&mut r, 72, &(volume / new).to_le_bytes());
    for (at, v) in [80, 84, 88].into_iter().zip(fields) {
        put(&mut r, at, &(v as u32).to_le_bytes());
    }
    (r[108], r[109]) = (new_shift, new_per);
    // the extended boot sectors have their mark at the end
    for i in 1..=8 {
        put(&mut r, (i + 1) * sector - 4, &[0, 0, 0x55, 0xAA]);
    }
    // the parameters of the maker: ten entries of 48 bytes
    put(&mut r, 9 * sector, &region[9 * old as usize..][..480]);
    let sum = exfat_checksum(&r[..11 * sector]).to_le_bytes();
    r[11 * sector..].chunks_exact_mut(4).for_each(|c| c.copy_from_slice(&sum));
    // the main region and its copy, and zeros over what was there of the old ones
    let mut boot = r.clone();
    boot.extend_from_slice(&r);
    boot.resize(boot.len().max(24 * old as usize).min(fat_at as usize), 0);
    Ok(Some(Arc::new(Converted { dev, boot })))
}
