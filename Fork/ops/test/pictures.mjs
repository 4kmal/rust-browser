// Small real pictures and zip archives, made here so that the tests and the seed data need no files.

import { crc32, deflateRawSync, deflateSync } from "node:zlib";

function chunk(type, data) {
    const out = Buffer.alloc(12 + data.length);
    out.writeUInt32BE(data.length, 0);
    out.write(type, 4, "latin1");
    data.copy(out, 8);
    out.writeUInt32BE(crc32(out.subarray(4, 8 + data.length)), 8 + data.length);
    return out;
}

// A PNG of `width` by `height`: `paint(x, y)` gives each pixel's [red, green, blue].
export function png(width, height, paint = () => [20, 23, 28]) {
    const header = Buffer.alloc(13);
    header.writeUInt32BE(width, 0);
    header.writeUInt32BE(height, 4);
    header.set([8, 2, 0, 0, 0], 8);
    const rows = Buffer.alloc(height * (1 + width * 3));
    for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) rows.set(paint(x, y), y * (1 + width * 3) + 1 + x * 3);
    }
    return new Uint8Array(Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), chunk("IHDR", header), chunk("IDAT", deflateSync(rows)), chunk("IEND", Buffer.alloc(0))]));
}

// The outline of a JPEG that says it is `width` by `height`: enough for reading its size, not for showing it.
export function jpegOutline(width, height) {
    const frame = Buffer.from([0xff, 0xc0, 0, 17, 8, height >> 8, height & 255, width >> 8, width & 255, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1]);
    const app = Buffer.from([0xff, 0xe0, 0, 16, 0x4a, 0x46, 0x49, 0x46, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0]);
    return new Uint8Array(Buffer.concat([Buffer.from([0xff, 0xd8]), app, frame, Buffer.from([0xff, 0xd9])]));
}

// A zip of `entries` ({ name, data, method = 8, flags = 0, stream = false }). `stream` writes an entry the way
// GitHub's uploader does: sizes zero in the header in front of the file, the real ones after it and in the directory.
export function zip(entries, { comment = "" } = {}) {
    const parts = [];
    const directory = [];
    let offset = 0;
    for (const entry of entries) {
        const name = Buffer.from(entry.name);
        const data = Buffer.from(entry.data);
        const method = entry.method ?? 8;
        const body = method === 8 ? deflateRawSync(data) : data;
        const flags = (entry.flags ?? 0) | (entry.stream ? 8 : 0);
        const sum = crc32(data);
        const local = Buffer.alloc(30);
        local.writeUInt32LE(0x04034b50, 0);
        local.writeUInt16LE(20, 4);
        local.writeUInt16LE(flags, 6);
        local.writeUInt16LE(method, 8);
        if (!entry.stream) {
            local.writeUInt32LE(sum, 14);
            local.writeUInt32LE(body.length, 18);
            local.writeUInt32LE(entry.statedSize ?? data.length, 22);
        }
        local.writeUInt16LE(name.length, 26);
        const descriptor = Buffer.alloc(entry.stream ? 16 : 0);
        if (entry.stream) {
            descriptor.writeUInt32LE(0x08074b50, 0);
            descriptor.writeUInt32LE(sum, 4);
            descriptor.writeUInt32LE(body.length, 8);
            descriptor.writeUInt32LE(data.length, 12);
        }
        const record = Buffer.alloc(46);
        record.writeUInt32LE(0x02014b50, 0);
        record.writeUInt16LE(20, 4);
        record.writeUInt16LE(20, 6);
        record.writeUInt16LE(flags, 8);
        record.writeUInt16LE(method, 10);
        record.writeUInt32LE(sum, 16);
        record.writeUInt32LE(entry.statedPacked ?? body.length, 20);
        record.writeUInt32LE(entry.statedSize ?? data.length, 24);
        record.writeUInt16LE(name.length, 28);
        record.writeUInt32LE(offset, 42);
        directory.push(record, name);
        parts.push(local, name, body, descriptor);
        offset += 30 + name.length + body.length + descriptor.length;
    }
    const directoryBytes = Buffer.concat(directory);
    const end = Buffer.alloc(22);
    end.writeUInt32LE(0x06054b50, 0);
    end.writeUInt16LE(entries.length, 8);
    end.writeUInt16LE(entries.length, 10);
    end.writeUInt32LE(directoryBytes.length, 12);
    end.writeUInt32LE(offset, 16);
    end.writeUInt16LE(Buffer.byteLength(comment), 20);
    return new Uint8Array(Buffer.concat([...parts, directoryBytes, end, Buffer.from(comment)]));
}
