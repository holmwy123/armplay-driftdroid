using System.Security.Cryptography;
using Translator.Core.Loading;
using Xunit;

namespace Translator.Tests;

// The managed SHA-256 / SHA-1 the Android translator uses must match the platform's exactly.
public class PortableHashTests
{
    [Fact]
    public void ManagedHashesMatchThePlatform()
    {
        var random = new Random(1234);
        foreach (var length in new[] { 0, 1, 3, 55, 56, 57, 63, 64, 65, 119, 120, 127, 128, 129, 1000, 4099, 65536, 1 << 20 })
        {
            var data = new byte[length];
            random.NextBytes(data);
            Assert.Equal(SHA256.HashData(data), PortableHash.ManagedSha256ForTests(data));
            Assert.Equal(SHA256.HashData(data), PortableHash.ManagedSha256ForTests(new MemoryStream(data)));
            Assert.Equal(SHA1.HashData(data), PortableHash.ManagedSha1ForTests(data));
        }
    }
}
