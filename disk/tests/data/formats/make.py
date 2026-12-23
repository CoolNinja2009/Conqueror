"""Makes the small files of this folder with the usual programs (Pillow, ffmpeg, tar of Windows), for tests/recover_carve.rs."""
import io, os, sqlite3, subprocess, sys, zipfile
from PIL import Image

os.chdir(sys.argv[1])
im = Image.effect_mandelbrot((96, 64), (-2, -1.5, 1, 1.5), 100).convert("RGB")
im.save("plain.jpg", quality=80)
im.save("progressive.jpg", progressive=True, quality=70)
im.save("picture.png")
im.quantize(16).save("moving.gif", save_all=True, append_images=[im.rotate(90).quantize(16)], duration=100)
im.save("lossy.webp", quality=60)
im.save("lossless.webp", lossless=True)
im.save("page.pdf")
im.save("page2.pdf")
Image.open("plain.jpg").save("page2.pdf", append=True)


class Stream(io.RawIOBase):
    """A target that can't seek, so zipfile writes the lengths after the data."""

    def __init__(self, f):
        self.f = f

    def writable(self):
        return True

    def write(self, b):
        return self.f.write(b)


with open("stream.zip", "wb") as f, zipfile.ZipFile(Stream(f), "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("a.txt", "hello " * 50)
    z.writestr("b/c.txt", os.urandom(300))
with zipfile.ZipFile("plain.zip", "w", zipfile.ZIP_STORED) as z:
    z.writestr("a.txt", "hello")
    z.comment = b"a comment"
with zipfile.ZipFile("text.docx", "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("[Content_Types].xml", "<Types/>")
    z.writestr("word/document.xml", "<w:document/>")
with zipfile.ZipFile("text.odt", "w") as z:
    z.writestr("mimetype", "application/vnd.oasis.opendocument.text")
    z.writestr("content.xml", "<x/>")
db = sqlite3.connect("data.sqlite")
db.execute("create table t(a)")
db.executemany("insert into t values(?)", [("row %d" % i,) for i in range(300)])
db.commit()
db.close()


def ff(*a):
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", *a], check=True)


tone = ["-f", "lavfi", "-i", "sine=440:duration=2"]
pic = ["-f", "lavfi", "-i", "testsrc=size=64x48:rate=5:duration=1"]
ff(*tone, "-b:a", "32k", "tagged.mp3")
ff(*tone, "-b:a", "32k", "-write_id3v1", "1", "-id3v2_version", "0", "plain.mp3")
ff(*tone, "-ar", "8000", "sound.flac")
ff(*tone, "-ar", "8000", "sound.wav")
ff(*tone, "-c:a", "libopus", "-b:a", "16k", "sound.opus")
ff(*tone, "-c:a", "aac", "-b:a", "32k", "sound.m4a")
ff(*pic, "-c:v", "libx264", "video.mp4")
ff(*pic, "-c:v", "libx264", "-movflags", "faststart", "video.mov")
ff(*pic, "-c:v", "mpeg4", "video.avi")
ff(*pic, "-c:v", "libx264", "video.mkv")
ff(*pic, "-c:v", "libvpx", "video.webm")
ff("-i", "plain.jpg", "-c:v", "libaom-av1", "-still-picture", "1", "photo.avif")
subprocess.run([r"C:\Windows\System32\tar.exe", "-c", "--format", "7zip", "-f", "packed.7z", "plain.jpg", "text.docx"], check=True)
