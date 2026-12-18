// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;

namespace EpicGames.ParallelZip;

/// <summary>
/// Constants and field conversions from the zip file format specification (PKWARE APPNOTE).
/// </summary>
internal static class ZipFormat
{
	public const uint LocalFileHeaderSignature = 0x04034b50;
	public const uint CentralDirectoryHeaderSignature = 0x02014b50;
	public const uint EndOfCentralDirectorySignature = 0x06054b50;
	public const uint Zip64EndOfCentralDirectorySignature = 0x06064b50;
	public const uint Zip64EndOfCentralDirectoryLocatorSignature = 0x07064b50;

	public const int LocalFileHeaderSize = 30;
	public const int CentralDirectoryHeaderSize = 46;
	public const int EndOfCentralDirectorySize = 22;
	public const int Zip64EndOfCentralDirectorySize = 56;
	public const int Zip64EndOfCentralDirectoryLocatorSize = 20;

	public const ushort Zip64ExtraFieldTag = 0x0001;
	public const ushort AlignmentExtraFieldTag = 0xD935; // Android APK alignment field
	public const int AlignmentExtraFieldSize = ExtraFieldHeaderSize + sizeof(ushort);

	/// <summary>
	/// An extra field starts with its two byte tag and two byte payload length.
	/// </summary>
	public const int ExtraFieldHeaderSize = 2 * sizeof(ushort);

	/// <summary>
	/// Size of a zip64 extra field in a local header. The format requires both the uncompressed and the compressed size
	/// to be present there whenever the field appears at all, so this is fixed.
	/// </summary>
	public const int Zip64LocalExtraSize = ExtraFieldHeaderSize + (2 * sizeof(ulong));

	/// <summary>
	/// Largest a zip64 extra field in a central directory header can be. Only the fields that overflowed are present, so
	/// this is the case where the uncompressed size, the compressed size and the local header offset all did.
	/// </summary>
	public const int Zip64CentralExtraMaxSize = ExtraFieldHeaderSize + (3 * sizeof(ulong));

	/// <summary>
	/// Largest local header before alignment, with the longest possible name and a zip64 extra field.
	/// </summary>
	public const int MaxLocalHeaderSize = LocalFileHeaderSize + UInt16.MaxValue + Zip64LocalExtraSize;
	public const ushort MethodStore = 0;
	public const ushort MethodDeflate = 8;
	public const ushort VersionNeededDefault = 20;
	public const ushort VersionNeededZip64 = 45;
	public const ushort Utf8NameFlag = 1 << 11;

	/// <summary>
	/// Host system values for the upper byte of a version made by field.
	/// </summary>
	public const byte HostMsDos = 0;
	public const byte HostUnix = 3;

	/// <summary>
	/// Version made by for a record describing the archive rather than one of its entries. No external attributes belong
	/// to such a record, so its host byte says nothing a reader can act on and is left as MS-DOS.
	/// </summary>
	public const ushort ArchiveVersionMadeBy = (HostMsDos << 8) | VersionNeededZip64;

	/// <summary>
	/// Largest output deflate can produce for an input of the given length.
	/// </summary>
	/// <remarks>
	/// An entry whose deflated size could exceed <see cref="UInt32.MaxValue"/> needs a zip64 record in its local header,
	/// and that has to be written before the compressed size is known, so the decision rests on this bound.
	///
	/// Deflate can make data larger. At <see cref="System.IO.Compression.CompressionLevel.Fastest"/>, which is zlib level
	/// one, the encoder emits fixed Huffman blocks and does not fall back to uncompressed ones; fixed Huffman codes the
	/// byte values 144 to 255 in nine bits, so uniformly random input expands by around 5.5%, and input contrived to use
	/// only those values would expand by 12.5%. This is zlib's own bound for that case, which covers it.
	/// </remarks>
	/// <seealso href="https://www.zlib.net/manual.html">zlib manual, deflateBound</seealso>
	/// <seealso href="https://datatracker.ietf.org/doc/html/rfc1951#section-3.2.6">RFC 1951 section 3.2.6, the fixed Huffman code lengths</seealso>
	public static long DeflateUpperBound(long length)
		=> length + (length >> 3) + (length >> 8) + (length >> 9) + 64;

	/// <summary>
	/// Host system in the high byte, zip specification version in the low byte, for an entry with the given external
	/// attributes.
	/// </summary>
	/// <remarks>
	/// A reader only honours the Unix mode in an entry's external attributes when the host byte says Unix, so the host
	/// byte follows the attributes rather than the platform doing the writing. Deriving it leaves the two self
	/// contradictory states unreachable: a mode recorded under an MS-DOS host, which readers discard, and a Unix host
	/// with no mode recorded, which declares mode 0000.
	///
	/// This is why it cannot simply always say Unix. Archives are routinely built on Windows from files that have no Unix
	/// mode to record, and claiming otherwise would describe every one of them as mode 0000.
	/// </remarks>
	/// <param name="externalAttributes">External attributes for the entry, whose upper sixteen bits hold the Unix mode</param>
	/// <seealso href="https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT">PKWARE APPNOTE.TXT section 4.4.2, version made by</seealso>
	public static ushort VersionMadeBy(int externalAttributes)
		=> (ushort)((((externalAttributes >> 16) != 0 ? HostUnix : HostMsDos) << 8) | VersionNeededZip64);

	/// <summary>
	/// Converts a timestamp to the packed MS-DOS date and time fields that a zip header carries.
	/// </summary>
	/// <remarks>
	/// Both fields are sixteen bits. The date packs the year relative to 1980 into bits 15 to 9, the month into bits 8 to
	/// 5 and the day into bits 4 to 0. The time packs the hour into bits 15 to 11, the minute into bits 10 to 5, and the
	/// second divided by two into bits 4 to 0, which is why the format only records even seconds.
	///
	/// The representable range follows from those widths: seven bits of year give 1980 to 2107. Anything earlier is
	/// clamped to the epoch, whose encoding is 1980-01-01, or (0 &lt;&lt; 9) | (1 &lt;&lt; 5) | 1.
	/// </remarks>
	/// <seealso href="https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-dosdatetimetofiletime">DosDateTimeToFileTime, which documents the bit layout</seealso>
	/// <seealso href="https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT">PKWARE APPNOTE.TXT section 4.4.6, last mod file time and date</seealso>
	public static (ushort Date, ushort Time) ToDosDateTime(DateTime value)
	{
		const int EpochYear = 1980;
		const int LastRepresentableYear = 2107;
		const ushort EpochDate = (0 << 9) | (1 << 5) | 1;

		if (value.Year < EpochYear)
		{
			return (EpochDate, 0);
		}
		if (value.Year > LastRepresentableYear)
		{
			value = new DateTime(LastRepresentableYear, 12, 31, 23, 59, 58, DateTimeKind.Unspecified);
		}

		ushort date = (ushort)(((value.Year - EpochYear) << 9) | (value.Month << 5) | value.Day);
		ushort time = (ushort)((value.Hour << 11) | (value.Minute << 5) | (value.Second >> 1));
		return (date, time);
	}

	/// <summary>
	/// Entry names outside ASCII have to be flagged so readers decode them as UTF-8.
	/// </summary>
	public static bool IsAscii(byte[] bytes)
	{
		foreach (byte b in bytes)
		{
			if (b >= 0x80)
			{
				return false;
			}
		}
		return true;
	}
}
