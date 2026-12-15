package org.opengrimdawn.android;

import java.io.IOException;
import java.util.Arrays;

/**
 * In-memory 32-bit PE32 HIGHLOW relocation rebaser matching tools/prepare_modules.py
 * and translator/rebase_pe.py so Steam/GOG root binaries work directly on Android.
 */
final class OgdPeRebaser {
    static final String[] REQUIRED_MODULES = {
            "Grim Dawn.exe",
            "Engine.dll",
            "Game.dll",
            "Direct3D11.dll",
            "DirectInput.dll",
            "DS8Sound.dll"
    };

    static final int[] TARGET_BASES = {
            0x00400000,
            0x10000000,
            0x11000000,
            0x12000000,
            0x12100000,
            0x12200000
    };

    private OgdPeRebaser() {}

    private static final class Section {
        final long va;
        final long vsize;
        final long rawOff;
        final long rawSize;

        Section(long va, long vsize, long rawOff, long rawSize) {
            this.va = va;
            this.vsize = vsize;
            this.rawOff = rawOff;
            this.rawSize = rawSize;
        }
    }

    private static int u16(byte[] b, int off) {
        return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
    }

    private static long u32(byte[] b, int off) {
        return ((long) b[off] & 0xFFL)
                | (((long) b[off + 1] & 0xFFL) << 8)
                | (((long) b[off + 2] & 0xFFL) << 16)
                | (((long) b[off + 3] & 0xFFL) << 24);
    }

    private static void putU32(byte[] b, int off, long val) {
        b[off] = (byte) (val & 0xFFL);
        b[off + 1] = (byte) ((val >>> 8) & 0xFFL);
        b[off + 2] = (byte) ((val >>> 16) & 0xFFL);
        b[off + 3] = (byte) ((val >>> 24) & 0xFFL);
    }

    private static Section findSection(Section[] sections, long rva) {
        for (Section s : sections) {
            long span = Math.max(s.vsize, s.rawSize);
            if (rva >= s.va && rva < s.va + span) {
                return s;
            }
        }
        return null;
    }

    private static long rvaU32(byte[] data, Section[] sections, long rva) {
        Section s = findSection(sections, rva);
        if (s == null) return 0L;
        long secOff = rva - s.va;
        if (secOff + 4L > s.rawSize || s.rawOff + secOff + 4L > data.length) return 0L;
        return u32(data, (int) (s.rawOff + secOff));
    }

    private static int rvaU16(byte[] data, Section[] sections, long rva) {
        Section s = findSection(sections, rva);
        if (s == null) return 0;
        long secOff = rva - s.va;
        if (secOff + 2L > s.rawSize || s.rawOff + secOff + 2L > data.length) return 0;
        return u16(data, (int) (s.rawOff + secOff));
    }

    static byte[] rebasePe32(byte[] src, int targetBaseInt) throws IOException {
        if (src == null || src.length < 0x100 || src[0] != 'M' || src[1] != 'Z') {
            throw new IOException("Invalid PE file header (missing MZ)");
        }
        byte[] data = Arrays.copyOf(src, src.length);
        long peLong = u32(data, 0x3C);
        if (peLong < 0 || peLong + 24L > data.length) {
            throw new IOException("Corrupt PE header offset");
        }
        int pe = (int) peLong;
        if (data[pe] != 'P' || data[pe + 1] != 'E' || data[pe + 2] != 0 || data[pe + 3] != 0) {
            throw new IOException("Invalid PE signature");
        }
        int machine = u16(data, pe + 4);
        if (machine != 0x014C) {
            throw new IOException("Not a 32-bit PE32 binary (select the root Grim Dawn folder, not x64/)");
        }
        int nsec = u16(data, pe + 6);
        int optSize = u16(data, pe + 20);
        int opt = pe + 24;
        if (opt + optSize + nsec * 40 > data.length || u16(data, opt) != 0x010B) {
            throw new IOException("Not a valid 32-bit PE32 optional header");
        }

        long imageBase = u32(data, opt + 28);
        long targetBase = (long) targetBaseInt & 0xFFFFFFFFL;
        if (imageBase == targetBase) {
            return data;
        }

        long ndirs = u32(data, opt + 92);
        Section[] sections = new Section[nsec];
        for (int i = 0; i < nsec; ++i) {
            int off = opt + optSize + 40 * i;
            long vsize = u32(data, off + 8);
            long va = u32(data, off + 12);
            long rawSize = u32(data, off + 16);
            long rawOff = u32(data, off + 20);
            sections[i] = new Section(va, vsize, rawOff, rawSize);
        }

        long delta = (targetBase - imageBase) & 0xFFFFFFFFL;
        if (ndirs > 5) {
            long relocRva = u32(data, opt + 96 + 5 * 8);
            long relocSize = u32(data, opt + 96 + 5 * 8 + 4);
            if (relocRva != 0 && relocSize != 0) {
                long p = relocRva;
                long end = relocRva + relocSize;
                while (p < end) {
                    long page = rvaU32(data, sections, p);
                    long block = rvaU32(data, sections, p + 4L);
                    if (block < 8L) break;
                    long count = (block - 8L) / 2L;
                    for (long i = 0; i < count; ++i) {
                        int entry = rvaU16(data, sections, p + 8L + 2L * i);
                        int type = (entry >>> 12) & 0xF;
                        if (type == 0) {
                            continue;
                        }
                        if (type != 3) {
                            throw new IOException("Unsupported PE relocation type " + type);
                        }
                        long siteRva = page + (entry & 0xFFFL);
                        Section sec = findSection(sections, siteRva);
                        if (sec == null) continue;
                        long secOff = siteRva - sec.va;
                        if (secOff + 4L > sec.rawSize || sec.rawOff + secOff + 4L > data.length) {
                            continue;
                        }
                        int fileOff = (int) (sec.rawOff + secOff);
                        long val = u32(data, fileOff);
                        putU32(data, fileOff, (val + delta) & 0xFFFFFFFFL);
                    }
                    p += block;
                }
            }
        }

        putU32(data, opt + 28, targetBase);
        return data;
    }
}
