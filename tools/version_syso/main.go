// Command version_syso writes the version data of ravager.exe as an object file (.syso) that the Go linker puts into the
// program (cmake/ravager.cmake). It reads a filled copy of src/version.rc.in, so all programs have the same data. It needs
// no rc.exe.
//
//	go run ./tools/version_syso <version.rc> <out.syso>
package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"os"
	"regexp"
	"strconv"
	"unicode/utf16"
)

var le = binary.LittleEndian

func wide(s string) []byte {
	var b []byte
	for _, u := range append(utf16.Encode([]rune(s)), 0) {
		b = le.AppendUint16(b, u)
	}
	return b
}

func pad(b []byte) []byte {
	for len(b)%4 != 0 {
		b = append(b, 0)
	}
	return b
}

// block is one part of the version data: its length, the length of its value, its kind (1: text), its name, the value and
// the blocks in it. Each part starts at a multiple of 4 bytes.
func block(name string, text bool, value []byte, valueLen int, children ...[]byte) []byte {
	b := le.AppendUint16([]byte{0, 0}, uint16(valueLen))
	kind := uint16(0)
	if text {
		kind = 1
	}
	b = append(pad(append(le.AppendUint16(b, kind), wide(name)...)), value...)
	for _, c := range children {
		b = append(pad(b), c...)
	}
	le.PutUint16(b, uint16(len(b)))
	return b
}

func run(in, out string) error {
	raw, err := os.ReadFile(in)
	if err != nil {
		return err
	}
	n := regexp.MustCompile(`(?m)^FILEVERSION (\d+),(\d+),(\d+),`).FindSubmatch(raw)
	values := regexp.MustCompile(`(?m)^\s*VALUE "(\w+)", "(.*)"\s*$`).FindAllSubmatch(raw, -1)
	if n == nil || len(values) == 0 {
		return fmt.Errorf("%s has no version data", in)
	}
	var v [3]uint32
	for i := range v {
		x, err := strconv.ParseUint(string(n[i+1]), 10, 16)
		if err != nil {
			return err
		}
		v[i] = uint32(x)
	}
	// VS_FIXEDFILEINFO: signature, structure version, file and product version, flags mask, flags, system, kind, subtype, date
	var fixed []byte
	for _, x := range []uint32{0xFEEF04BD, 0x10000, v[0]<<16 | v[1], v[2] << 16, v[0]<<16 | v[1], v[2] << 16, 0x3F, 0, 0x40004, 1, 0, 0, 0} {
		fixed = le.AppendUint32(fixed, x)
	}
	var strs [][]byte
	for _, m := range values {
		text := wide(string(m[2]))
		strs = append(strs, block(string(m[1]), true, text, len(text)/2))
	}
	info := block("VS_VERSION_INFO", false, fixed, len(fixed),
		block("StringFileInfo", true, nil, 0, block("040904b0", true, nil, 0, strs...)),
		block("VarFileInfo", true, nil, 0, block("Translation", false, []byte{0x09, 0x04, 0xB0, 0x04}, 4)))

	// The section .rsrc: three folders (kind 16, number 1, language 1033), one entry with the place of the data, the data
	var rsrc []byte
	folder := func(id, next uint32) {
		rsrc = append(rsrc, make([]byte, 12)...)
		rsrc = le.AppendUint32(rsrc, 1<<16) // no names, one number
		rsrc = le.AppendUint32(le.AppendUint32(rsrc, id), next)
	}
	folder(16, 1<<31|24)
	folder(1, 1<<31|48)
	folder(1033, 72)
	for _, x := range []uint32{88, uint32(len(info)), 0, 0} { // the linker adds the address of the section to 88
		rsrc = le.AppendUint32(rsrc, x)
	}
	rsrc = pad(append(rsrc, info...))

	var o bytes.Buffer
	const head = 20 + 40
	relocs := uint32(head + len(rsrc))
	put := func(x ...any) {
		for _, y := range x {
			_ = binary.Write(&o, le, y) // a bytes.Buffer has no errors
		}
	}
	name := [8]byte{'.', 'r', 's', 'r', 'c'}
	put(uint16(0x8664), uint16(1), uint32(0), relocs+10, uint32(1), uint16(0), uint16(0))                                         // AMD64, one section, one symbol
	put(name, uint32(0), uint32(0), uint32(len(rsrc)), uint32(head), relocs, uint32(0), uint16(1), uint16(0), uint32(0x40000040)) // data that can be read
	put(rsrc, uint32(72), uint32(0), uint16(3))                                                                                   // IMAGE_REL_AMD64_ADDR32NB
	put(name, uint32(0), int16(1), uint16(0), uint8(3), uint8(0), uint32(4))                                                      // the section symbol, no long names
	return os.WriteFile(out, o.Bytes(), 0o644)
}

func main() {
	if len(os.Args) != 3 {
		fmt.Fprintln(os.Stderr, "usage: version_syso <version.rc> <out.syso>")
		os.Exit(2)
	}
	if err := run(os.Args[1], os.Args[2]); err != nil {
		fmt.Fprintln(os.Stderr, "version_syso:", err)
		os.Exit(1)
	}
}
