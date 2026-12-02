/* ScummVM - Graphic Adventure Engine
 *
 * ScummVM is the legal property of its developers, whose names
 * are too numerous to list here. Please refer to the COPYRIGHT
 * file distributed with this source distribution.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

// Based on eos' Bink decoder which is in turn
// based quite heavily on the Bink decoder found in FFmpeg.
// Many thanks to Kostya Shishkov for doing the hard work.

#include "common/scummsys.h"

#ifdef USE_BINK

#ifndef VIDEO_BINK_DECODER_H
#define VIDEO_BINK_DECODER_H

#include "common/array.h"
#include "common/endian.h"
#include "common/rational.h"

#include "video/video_decoder.h"

#include "graphics/surface.h"

namespace Audio {
class AudioStream;
class QueuingAudioStream;
}

namespace Common {
class SeekableReadStream;
}

namespace Math {
class RDFT;
class DCT;
}

namespace Graphics {
struct Surface;
}

namespace Video {

/**
 * Decoder for Bink videos.
 *
 * Video decoder used in engines:
 *  - scumm (he)
 */
class BinkDecoder : public VideoDecoder {
public:
	BinkDecoder();
	~BinkDecoder();

	bool loadStream(Common::SeekableReadStream *stream) override;
	void close() override;

	Common::Rational getFrameRate();
	/** Whether the loaded video carries an alpha plane. */
	bool hasAlpha() const;
	/** Output 2x2-downsampled frames (half width/height) when no alpha plane is present. */
	void setHalfResolutionOutput(bool enable);
	/** Decode up to maxFrames due frames, deferring RGB conversion until the final frame. */
	const Graphics::Surface *decodeNextFrameCatchUp(uint maxFrames = 2);

protected:
	void readNextPacket() override;
	bool supportsAudioTrackSwitching() const override { return true; }
	AudioTrack *getAudioTrack(int index) override;
	bool seekIntern(const Audio::Timestamp &time) override;
	uint32 findKeyFrame(uint32 frame) const;

private:
	/** Fast inline 32-bit-padded LSB memory bit reader (zero virtual calls per bit). */
	class BinkBitReader {
	public:
		BinkBitReader(const byte *data, uint32 byteSize) :
				_data(data),
				_validBytes(byteSize & ~3u),
				_bytePos(0),
				_bitBuf(0),
				_bitsLeft(0),
				_bitPos(0),
				_bitSize((byteSize & ~3u) * 8u) {
		}

		FORCEINLINE void ensure16() {
			if (_bitsLeft <= 16) {
				const uint32 w = (_bytePos < _validBytes) ? READ_LE_UINT16(_data + _bytePos) : 0u;
				_bytePos += 2;
				_bitBuf |= w << _bitsLeft;
				_bitsLeft += 16;
			}
		}

		FORCEINLINE uint getBit() {
			if (_bitsLeft == 0) {
				const uint32 w = (_bytePos < _validBytes) ? READ_LE_UINT16(_data + _bytePos) : 0u;
				_bytePos += 2;
				_bitBuf = w;
				_bitsLeft = 16;
			}
			const uint b = _bitBuf & 1u;
			_bitBuf >>= 1;
			--_bitsLeft;
			++_bitPos;
			return b;
		}

		template<int n>
		FORCEINLINE uint32 getBits() {
			static_assert(n >= 0 && n <= 32, "BinkBitReader::getBits<n> out of range");
			if (n == 0)
				return 0;
			if (n > 16)
				return getBits((uint32)n);
			ensure16();
			const uint32 v = _bitBuf & ((1u << n) - 1u);
			_bitBuf >>= n;
			_bitsLeft -= n;
			_bitPos += n;
			return v;
		}

		FORCEINLINE uint32 getBits(uint32 n) {
			if (n == 0)
				return 0;
			if (n <= 16) {
				ensure16();
				const uint32 v = _bitBuf & ((1u << n) - 1u);
				_bitBuf >>= n;
				_bitsLeft -= (int)n;
				_bitPos += n;
				return v;
			}
			const uint32 lo = getBits<16>();
			const uint32 rem = (n <= 32) ? (n - 16) : 16;
			ensure16();
			const uint32 hi = _bitBuf & ((1u << rem) - 1u);
			_bitBuf >>= rem;
			_bitsLeft -= (int)rem;
			_bitPos += rem;
			return lo | (hi << 16);
		}

		FORCEINLINE uint32 peek7() {
			ensure16();
			return _bitBuf & 0x7Fu;
		}

		FORCEINLINE void consume(uint32 n) {
			_bitBuf >>= n;
			_bitsLeft -= (int)n;
			_bitPos += n;
		}

		void skip(uint32 n) {
			while (n > 16) {
				getBits<16>();
				n -= 16;
			}
			if (n > 0)
				getBits(n);
		}

		FORCEINLINE uint32 pos() const { return _bitPos; }
		FORCEINLINE uint32 size() const { return _bitSize; }

	private:
		const byte *_data;
		uint32 _validBytes;
		uint32 _bytePos;
		uint32 _bitBuf;
		int _bitsLeft;
		uint32 _bitPos;
		uint32 _bitSize;
	};

	static const int kAudioChannelsMax  = 2;
	static const int kAudioBlockSizeMax = (kAudioChannelsMax << 11);

	enum AudioCodec {
		kAudioCodecDCT,
		kAudioCodecRDFT
	};

	/** An audio track. */
	struct AudioInfo {
		uint16 flags;

		uint32 sampleRate;
		uint8  channels;

		uint32 outSampleRate;
		uint8  outChannels;

		AudioCodec codec;

		uint32 sampleCount;

		BinkBitReader *bits;

		bool first;

		uint32 frameLen;
		uint32 overlapLen;

		uint32 blockSize;

		uint32  bandCount;
		uint32 *bands;

		float root;

		float coeffs[16 * kAudioBlockSizeMax];
		int16 prevCoeffs[kAudioBlockSizeMax];

		float *coeffsPtr[kAudioChannelsMax];

		Math::RDFT *rdft;
		Math::DCT  *dct;

		AudioInfo();
		~AudioInfo();
	};

	/** A video frame. */
	struct VideoFrame {
		bool keyFrame;

		uint32 offset;
		uint32 size;

		BinkBitReader *bits;

		VideoFrame();
		~VideoFrame();
	};

	class BinkVideoTrack : public FixedRateVideoTrack {
	public:
		BinkVideoTrack(uint32 width, uint32 height, uint32 frameCount, const Common::Rational &frameRate, bool swapPlanes, bool hasAlpha, uint32 id);
		~BinkVideoTrack();

		uint16 getWidth() const override { return _width; }
		uint16 getHeight() const  override{ return _height; }
		Graphics::PixelFormat getPixelFormat() const override { return _pixelFormat; }
		bool hasAlpha() const { return _hasAlpha; }
		bool setOutputPixelFormat(const Graphics::PixelFormat &format) override {
			if (format.bytesPerPixel != 2 && format.bytesPerPixel != 4)
				return false;
			_pixelFormat = format;
			return true;
		}

		int getCurFrame() const override { return _curFrame; }
		int getFrameCount() const override { return _frameCount; }
		const Graphics::Surface *decodeNextFrame() override { return _surface; }
		bool isSeekable() const  override{ return true; }
		bool seek(const Audio::Timestamp &time) override { return true; }
		bool rewind() override;
		void setCurFrame(uint32 frame) { _curFrame = frame; }

		/** Decode a video packet. */
		void decodePacket(VideoFrame &frame);
		void setHalfResolutionOutput(bool enable);
		void setDeferColorConversion(bool defer) { _deferColorConversion = defer; }
		const Graphics::Surface *convertDeferredFrame();

		Common::Rational getFrameRate() const override { return _frameRate; }

	private:
		/** A decoder state. */
		struct DecodeContext {
			VideoFrame *video;

			uint32 planeIdx;

			uint32 blockX;
			uint32 blockY;

			byte *dest;
			byte *prev;

			byte *destStart, *destEnd;
			byte *prevStart, *prevEnd;

			uint32 pitch;

			const int *coordMap;
			const int *coordScaledMap1;
			const int *coordScaledMap2;
			const int *coordScaledMap3;
			const int *coordScaledMap4;
		};

		/** IDs for different data types used in Bink video codec. */
		enum Source {
			kSourceBlockTypes    = 0, ///< 8x8 block types.
			kSourceSubBlockTypes    , ///< 16x16 block types (a subset of 8x8 block types).
			kSourceColors           , ///< Pixel values used for different block types.
			kSourcePattern          , ///< 8-bit values for 2-color pattern fill.
			kSourceXOff             , ///< X components of motion value.
			kSourceYOff             , ///< Y components of motion value.
			kSourceIntraDC          , ///< DC values for intrablocks with DCT.
			kSourceInterDC          , ///< DC values for interblocks with DCT.
			kSourceRun              , ///< Run lengths for special fill block.

			kSourceMAX
		};

		/** Bink video block types. */
		enum BlockType {
			kBlockSkip    = 0,  ///< Skipped block.
			kBlockScaled     ,  ///< Block has size 16x16.
			kBlockMotion     ,  ///< Block is copied from previous frame with some offset.
			kBlockRun        ,  ///< Block is composed from runs of colors with custom scan order.
			kBlockResidue    ,  ///< Motion block with some difference added.
			kBlockIntra      ,  ///< Intra DCT block.
			kBlockFill       ,  ///< Block is filled with single color.
			kBlockInter      ,  ///< Motion block with DCT applied to the difference.
			kBlockPattern    ,  ///< Block is filled with two colors following custom pattern.
			kBlockRaw           ///< Uncoded 8x8 block.
		};

		/** Data structure for decoding and tranlating Huffman'd data. */
		struct Huffman {
			int  index;       ///< Index of the Huffman codebook to use.
			byte symbols[16]; ///< Huffman symbol => Bink symbol tranlation list.
		};

		/** Data structure used for decoding a single Bink data type. */
		struct Bundle {
			int countLengths[2]; ///< Lengths of number of entries to decode (in bits).
			int countLength;     ///< Length of number of entries to decode (in bits) for the current plane.

			Huffman huffman; ///< Huffman codebook.

			byte *data;    ///< Buffer for decoded symbols.
			byte *dataEnd; ///< Buffer end.

			byte *curDec; ///< Pointer to the data that wasn't yet decoded.
			byte *curPtr; ///< Pointer to the data that wasn't yet read.
		};

		int _curFrame;
		int _frameCount;

		Graphics::Surface *_surface;
		Graphics::PixelFormat _pixelFormat;
		uint16 _width;
		uint16 _height;
		int _surfaceWidth; ///< The actual surface width
		int _surfaceHeight; ///< The actual surface height

		uint32 _id; ///< The BIK FourCC.

		bool _hasAlpha;   ///< Do video frames have alpha?
		bool _swapPlanes; ///< Are the planes ordered (A)YVU instead of (A)YUV?
		bool _halfResOutput;
		bool _deferColorConversion;

		void convertPlanesToSurface(byte *const planes[4]);

		Common::Rational _frameRate;

		Bundle _bundles[kSourceMAX]; ///< Bundles for decoding all data types.

		/** Huffman codebooks to use for decoding high nibbles in color data types. */
		Huffman _colHighHuffman[16];
		/** Value of the last decoded high nibble in color data types. */
		int _colLastVal;

		uint32 _yBlockWidth;   ///< Width of the Y plane in blocks
		uint32 _yBlockHeight;  ///< Height of the Y plane in blocks
		uint32 _uvBlockWidth;  ///< Width of the U and V planes in blocks
		uint32 _uvBlockHeight; ///< Height of the U and V planes in blocks

		int _coordMap[2][64];
		int _coordScaledMap1[2][64];
		int _coordScaledMap2[2][64];
		int _coordScaledMap3[2][64];
		int _coordScaledMap4[2][64];

		byte *_curPlanes[4]; ///< The 4 color planes, YUVA, current frame.
		byte *_oldPlanes[4]; ///< The 4 color planes, YUVA, last frame.

		/** Initialize the bundles. */
		void initBundles();
		/** Deinitialize the bundles. */
		void deinitBundles();

		/** Initialize the Huffman decoders. */
		void initHuffman();

		/** Decode a plane. */
		void decodePlane(VideoFrame &video, int planeIdx, bool isChroma);

		/** Read/Initialize a bundle for decoding a plane. */
		void readBundle(VideoFrame &video, Source source);

		/** Read the symbols for a Huffman code. */
		void readHuffman(VideoFrame &video, Huffman &huffman);
		/** Merge two Huffman symbol lists. */
		void mergeHuffmanSymbols(VideoFrame &video, byte *dst, const byte *src, int size);

		/** Read and translate a symbol out of a Huffman code. */
		byte getHuffmanSymbol(VideoFrame &video, Huffman &huffman);

		/** Get a direct value out of a bundle. */
		FORCEINLINE int32 getBundleValue(Source source) {
			if ((source < kSourceXOff) || (source == kSourceRun))
				return *_bundles[source].curPtr++;

			if ((source == kSourceXOff) || (source == kSourceYOff))
				return (int8)*_bundles[source].curPtr++;

			int16 ret = *((int16 *)_bundles[source].curPtr);
			_bundles[source].curPtr += 2;
			return ret;
		}
		/** Read a count value out of a bundle. */
		uint32 readBundleCount(VideoFrame &video, Bundle &bundle);

		// Handle the block types
		void blockSkip         (DecodeContext &ctx);
		void blockScaledSkip   (DecodeContext &ctx);
		void blockScaledRun    (DecodeContext &ctx);
		void blockScaledIntra  (DecodeContext &ctx);
		void blockScaledFill   (DecodeContext &ctx);
		void blockScaledPattern(DecodeContext &ctx);
		void blockScaledRaw    (DecodeContext &ctx);
		void blockScaled       (DecodeContext &ctx);
		void blockMotion       (DecodeContext &ctx);
		void blockRun          (DecodeContext &ctx);
		void blockResidue      (DecodeContext &ctx);
		void blockIntra        (DecodeContext &ctx);
		void blockFill         (DecodeContext &ctx);
		void blockInter        (DecodeContext &ctx);
		void blockPattern      (DecodeContext &ctx);
		void blockRaw          (DecodeContext &ctx);

		// Read the bundles
		void readRuns        (VideoFrame &video, Bundle &bundle);
		void readMotionValues(VideoFrame &video, Bundle &bundle);
		void readBlockTypes  (VideoFrame &video, Bundle &bundle);
		void readPatterns    (VideoFrame &video, Bundle &bundle);
		void readColors      (VideoFrame &video, Bundle &bundle);
		template<int startBits, bool hasSign>
		void readDCS         (VideoFrame &video, Bundle &bundle);
		void readDCTCoeffs   (VideoFrame &video, int32 *block, bool isIntra);
		void readResidue     (VideoFrame &video, int16 *block, int masksCount);

		// Bink video IDCT
		void IDCT(int32 *block);
		void IDCTPut(DecodeContext &ctx, int32 *block);
		void IDCTAdd(DecodeContext &ctx, int32 *block);
	};

public:
	/** An audio track, which Bink 2 videos have as well. */
	class BinkAudioTrack : public AudioTrack {
	public:
		/** The rate and the flags of the track, as the header of the video has them. */
		BinkAudioTrack(uint16 sampleRate, uint16 flags, Audio::Mixer::SoundType soundType);
		~BinkAudioTrack();

		/** Decode an audio packet of size bytes from packet memory. */
		void decodePacket(const byte *data, uint32 size);
		/** Decode the audio packet of size bytes at the position of the stream. */
		void decodePacket(Common::SeekableReadStream &stream, uint32 size);

		bool seek(const Audio::Timestamp &time) override;
		bool isSeekable() const override { return true; }
		void skipSamples(const Audio::Timestamp &length);
		int getRate();

	protected:
		Audio::AudioStream *getAudioStream() const override;

	private:
		AudioInfo *_audioInfo;
		Audio::QueuingAudioStream *_audioStream;

		float getFloat();

		/** Decode an audio block. */
		void audioBlock(int16 *out);
		/** Decode a DCT'd audio block. */
		void audioBlockDCT();
		/** Decode a RDFT'd audio block. */
		void audioBlockRDFT();

		void readAudioCoeffs(float *coeffs);

		static void floatToInt16Interleave(int16 *dst, const float **src, uint32 length, uint8 channels);
	};

private:
	Common::SeekableReadStream *_bink;
	byte *_packetBuffer;
	uint32 _packetBufferCap;

	uint32 _audioTrackCount;               ///< The number of audio tracks.
	Common::Array<VideoFrame> _frames;      ///< All video frames.

	static void initAudioTrack(AudioInfo &audio);
};

} // End of namespace Video

#endif // VIDEO_BINK_DECODER_H

#endif // USE_BINK
