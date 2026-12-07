// Reads the small zip that GitHub hands out for a job's artifact, and checks that a file from it is a picture.
// Nothing here trusts the archive: sizes are capped before anything is unpacked, and only the names asked for are read.

const decoder = new TextDecoder();

function u16(bytes, at) {
    return bytes[at] | (bytes[at + 1] << 8);
}

function u32(bytes, at) {
    return (bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16) | (bytes[at + 3] << 24)) >>> 0;
}

function u16be(bytes, at) {
    return (bytes[at] << 8) | bytes[at + 1];
}

function u32be(bytes, at) {
    return ((bytes[at] << 24) | (bytes[at + 1] << 16) | (bytes[at + 2] << 8) | bytes[at + 3]) >>> 0;
}

// Unpacks deflated bytes into exactly `size` bytes, or answers null: more, fewer, or bytes that are not deflate.
async function inflate(bytes, size) {
    try {
        const reader = new Blob([bytes]).stream().pipeThrough(new DecompressionStream("deflate-raw")).getReader();
        const out = new Uint8Array(size);
        let offset = 0;
        for (;;) {
            const { done, value } = await reader.read();
            if (done) break;
            if (offset + value.byteLength > size) {
                await reader.cancel().catch(() => {});
                return null;
            }
            out.set(value, offset);
            offset += value.byteLength;
        }
        return offset === size ? out : null;
    } catch {
        return null;
    }
}

const END_RECORD = 0x06054b50;
const DIRECTORY_ENTRY = 0x02014b50;
const LOCAL_HEADER = 0x04034b50;
const NOT_IN_32_BITS = 0xffffffff;

// The files of a zip whose names are keys of `caps`, each no larger than its cap in bytes: Map(name -> Uint8Array).
// Answers null for anything else than a plain small zip: no end record, more than 16 entries, an encrypted entry, a
// way of packing other than stored or deflated, sizes that need zip64, a file over its cap, or bytes that end early.
export async function unzip(bytes, caps) {
    // The end record is the last thing in the file, before a comment of at most 65,535 bytes.
    let end = -1;
    for (let at = bytes.length - 22; at >= Math.max(0, bytes.length - 22 - 65535); at--) {
        if (u32(bytes, at) === END_RECORD) {
            end = at;
            break;
        }
    }
    if (end < 0) return null;
    const count = u16(bytes, end + 10);
    let at = u32(bytes, end + 16);
    if (count > 16 || at === NOT_IN_32_BITS) return null;

    const files = new Map();
    for (let entry = 0; entry < count; entry++) {
        if (at + 46 > bytes.length || u32(bytes, at) !== DIRECTORY_ENTRY) return null;
        const flags = u16(bytes, at + 8);
        const method = u16(bytes, at + 10);
        // NB: The sizes come from the directory. The uploader writes entries as a stream, which leaves them zero in
        //     the header in front of each file.
        const packed = u32(bytes, at + 20);
        const size = u32(bytes, at + 24);
        const nameLength = u16(bytes, at + 28);
        const local = u32(bytes, at + 42);
        if (at + 46 + nameLength > bytes.length) return null;
        const name = decoder.decode(bytes.subarray(at + 46, at + 46 + nameLength));
        at += 46 + nameLength + u16(bytes, at + 30) + u16(bytes, at + 32);
        if (!Object.hasOwn(caps, name)) continue;

        if (flags & 1) return null;
        if (method !== 0 && method !== 8) return null;
        if (packed === NOT_IN_32_BITS || size === NOT_IN_32_BITS || local === NOT_IN_32_BITS) return null;
        if (size > caps[name]) return null;
        if (local + 30 > bytes.length || u32(bytes, local) !== LOCAL_HEADER) return null;
        const start = local + 30 + u16(bytes, local + 26) + u16(bytes, local + 28);
        if (start + packed > bytes.length) return null;
        const body = bytes.subarray(start, start + packed);
        if (method === 0) {
            if (packed !== size) return null;
            files.set(name, body.slice());
        } else {
            const content = await inflate(body, size);
            if (!content) return null;
            files.set(name, content);
        }
    }
    return files;
}

const PNG_SIGNATURE = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];
const PNG_END = [0, 0, 0, 0, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82];
const LARGEST_SIDE = 4096;

function sized(type, width, height) {
    if (width < 1 || height < 1 || width > LARGEST_SIDE || height > LARGEST_SIDE) return null;
    return { type, width, height };
}

// What a picture is, from its own bytes: { type: "image/png" | "image/jpeg", width, height }, or null when it is
// neither, is cut short, or is larger than 4096 on a side. Its name and what its sender calls it count for nothing.
export function imageInfo(bytes) {
    if (bytes.length >= 45 && PNG_SIGNATURE.every((byte, index) => bytes[index] === byte)) {
        // The header comes first, and the end chunk last.
        if (u32be(bytes, 12) !== 0x49484452) return null;
        if (!PNG_END.every((byte, index) => bytes[bytes.length - 12 + index] === byte)) return null;
        return sized("image/png", u32be(bytes, 16), u32be(bytes, 20));
    }
    if (bytes.length >= 12 && bytes[0] === 0xff && bytes[1] === 0xd8 && bytes[bytes.length - 2] === 0xff && bytes[bytes.length - 1] === 0xd9) {
        // Segments up to the first frame header, which tells the size.
        let at = 2;
        while (at + 9 <= bytes.length) {
            if (bytes[at] !== 0xff) return null;
            const marker = bytes[at + 1];
            if (marker === 0xff) {
                at += 1;
                continue;
            }
            if (marker === 0x01 || (marker >= 0xd0 && marker <= 0xd8)) {
                at += 2;
                continue;
            }
            if (marker === 0xda || marker === 0xd9) return null;
            const length = u16be(bytes, at + 2);
            if (length < 2) return null;
            if (marker >= 0xc0 && marker <= 0xcf && marker !== 0xc4 && marker !== 0xc8 && marker !== 0xcc) {
                return sized("image/jpeg", u16be(bytes, at + 7), u16be(bytes, at + 5));
            }
            at += 2 + length;
        }
    }
    return null;
}
