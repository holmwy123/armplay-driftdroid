using System.Collections.Generic;
using System.Text.Json.Serialization;
using Translator.Core.Mods;

namespace Translator.Core.IO;

/// <summary>
/// Compile-time JSON metadata for the documents the base build writes and reads. The Android build of
/// the translator (NativeAOT, run by ArmPlay on the phone) cannot make System.Text.Json's converters
/// at run time; with these it does not need to. JsonOutput's options try this first and fall back to
/// reflection for anything not listed here.
/// </summary>
[JsonSerializable(typeof(BaseManifest))]
[JsonSerializable(typeof(IReadOnlyList<BaseFunctionRangeMetadata>))]
[JsonSerializable(typeof(BaseTranslationOutputMetadata))]
[JsonSerializable(typeof(BaseTranslationModAwareness))]
internal partial class TranslatorJsonContext : JsonSerializerContext
{
}
