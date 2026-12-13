using System.Buffers.Binary;
using System.Runtime.InteropServices;
using System.Security.Cryptography;

namespace Translator.Core.Loading;

/// <summary>
/// SHA-256 and SHA-1 that also work in the Android build of the translator (NativeAOT, linux-bionic),
/// which ArmPlay runs on the phone: there .NET's System.Security.Cryptography looks for OpenSSL, which
/// Android does not have. Everywhere else the platform's own implementation is used, unchanged.
/// </summary>
public static class PortableHash
{
    private static readonly bool UseManaged =
        RuntimeInformation.RuntimeIdentifier.Contains("bionic", StringComparison.OrdinalIgnoreCase) ||
        Environment.GetEnvironmentVariable("MKW_TRANSLATOR_MANAGED_HASH") == "1";

    public static byte[] Sha256(ReadOnlySpan<byte> data) =>
        UseManaged ? ManagedSha256.Hash(data) : SHA256.HashData(data);

    public static byte[] Sha256(Stream stream)
    {
        if (!UseManaged)
        {
            return SHA256.HashData(stream);
        }
        var sha = new ManagedSha256();
        var buffer = new byte[1 << 20];
        int read;
        while ((read = stream.Read(buffer, 0, buffer.Length)) > 0)
        {
            sha.Append(buffer.AsSpan(0, read));
        }
        return sha.Finish();
    }

    public static byte[] Sha1(ReadOnlySpan<byte> data) =>
        UseManaged ? ManagedSha1.Hash(data) : SHA1.HashData(data);

    /// <summary>The managed implementations themselves, for the tests that compare them with the platform's.</summary>
    public static byte[] ManagedSha256ForTests(ReadOnlySpan<byte> data) => ManagedSha256.Hash(data);

    public static byte[] ManagedSha256ForTests(Stream stream)
    {
        var sha = new ManagedSha256();
        var buffer = new byte[4099];
        int read;
        while ((read = stream.Read(buffer, 0, buffer.Length)) > 0)
        {
            sha.Append(buffer.AsSpan(0, read));
        }
        return sha.Finish();
    }

    public static byte[] ManagedSha1ForTests(ReadOnlySpan<byte> data) => ManagedSha1.Hash(data);

    private sealed class ManagedSha256
    {
        private static readonly uint[] K =
        {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };

        private readonly uint[] _h = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
        private readonly byte[] _block = new byte[64];
        private readonly uint[] _w = new uint[64];
        private int _blockLength;
        private ulong _totalLength;

        public static byte[] Hash(ReadOnlySpan<byte> data)
        {
            var sha = new ManagedSha256();
            sha.Append(data);
            return sha.Finish();
        }

        public void Append(ReadOnlySpan<byte> data)
        {
            _totalLength += (ulong)data.Length;
            if (_blockLength > 0)
            {
                var take = Math.Min(64 - _blockLength, data.Length);
                data[..take].CopyTo(_block.AsSpan(_blockLength));
                _blockLength += take;
                data = data[take..];
                if (_blockLength < 64)
                {
                    return;
                }
                Compress(_block);
                _blockLength = 0;
            }
            while (data.Length >= 64)
            {
                Compress(data[..64]);
                data = data[64..];
            }
            data.CopyTo(_block);
            _blockLength = data.Length;
        }

        public byte[] Finish()
        {
            var bitLength = _totalLength * 8;
            Span<byte> pad = stackalloc byte[128];
            pad.Clear();
            pad[0] = 0x80;
            var padLength = (_blockLength < 56 ? 56 : 120) - _blockLength;
            BinaryPrimitives.WriteUInt64BigEndian(pad.Slice(padLength, 8), bitLength);
            var total = _totalLength;
            Append(pad[..(padLength + 8)]);
            _totalLength = total;
            var result = new byte[32];
            for (var i = 0; i < 8; i++)
            {
                BinaryPrimitives.WriteUInt32BigEndian(result.AsSpan(i * 4), _h[i]);
            }
            return result;
        }

        private void Compress(ReadOnlySpan<byte> block)
        {
            var w = _w;
            for (var i = 0; i < 16; i++)
            {
                w[i] = BinaryPrimitives.ReadUInt32BigEndian(block[(i * 4)..]);
            }
            for (var i = 16; i < 64; i++)
            {
                var s0 = uint.RotateRight(w[i - 15], 7) ^ uint.RotateRight(w[i - 15], 18) ^ (w[i - 15] >> 3);
                var s1 = uint.RotateRight(w[i - 2], 17) ^ uint.RotateRight(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            uint a = _h[0], b = _h[1], c = _h[2], d = _h[3], e = _h[4], f = _h[5], g = _h[6], h = _h[7];
            for (var i = 0; i < 64; i++)
            {
                var s1 = uint.RotateRight(e, 6) ^ uint.RotateRight(e, 11) ^ uint.RotateRight(e, 25);
                var ch = (e & f) ^ (~e & g);
                var t1 = h + s1 + ch + K[i] + w[i];
                var s0 = uint.RotateRight(a, 2) ^ uint.RotateRight(a, 13) ^ uint.RotateRight(a, 22);
                var maj = (a & b) ^ (a & c) ^ (b & c);
                var t2 = s0 + maj;
                h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
            }
            _h[0] += a; _h[1] += b; _h[2] += c; _h[3] += d; _h[4] += e; _h[5] += f; _h[6] += g; _h[7] += h;
        }
    }

    private static class ManagedSha1
    {
        public static byte[] Hash(ReadOnlySpan<byte> data)
        {
            uint h0 = 0x67452301, h1 = 0xEFCDAB89, h2 = 0x98BADCFE, h3 = 0x10325476, h4 = 0xC3D2E1F0;
            var paddedLength = ((data.Length + 8) / 64 + 1) * 64;
            var message = new byte[paddedLength];
            data.CopyTo(message);
            message[data.Length] = 0x80;
            BinaryPrimitives.WriteUInt64BigEndian(message.AsSpan(paddedLength - 8), (ulong)data.Length * 8);
            var w = new uint[80];
            for (var offset = 0; offset < paddedLength; offset += 64)
            {
                for (var i = 0; i < 16; i++)
                {
                    w[i] = BinaryPrimitives.ReadUInt32BigEndian(message.AsSpan(offset + i * 4));
                }
                for (var i = 16; i < 80; i++)
                {
                    w[i] = uint.RotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
                }
                uint a = h0, b = h1, c = h2, d = h3, e = h4;
                for (var i = 0; i < 80; i++)
                {
                    uint f, k;
                    if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
                    else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
                    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
                    else { f = b ^ c ^ d; k = 0xCA62C1D6; }
                    var temp = uint.RotateLeft(a, 5) + f + e + k + w[i];
                    e = d; d = c; c = uint.RotateLeft(b, 30); b = a; a = temp;
                }
                h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
            }
            var result = new byte[20];
            BinaryPrimitives.WriteUInt32BigEndian(result.AsSpan(0), h0);
            BinaryPrimitives.WriteUInt32BigEndian(result.AsSpan(4), h1);
            BinaryPrimitives.WriteUInt32BigEndian(result.AsSpan(8), h2);
            BinaryPrimitives.WriteUInt32BigEndian(result.AsSpan(12), h3);
            BinaryPrimitives.WriteUInt32BigEndian(result.AsSpan(16), h4);
            return result;
        }
    }
}
