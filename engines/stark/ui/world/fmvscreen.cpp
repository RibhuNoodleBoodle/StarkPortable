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

#include "common/rect.h"

#ifdef __PSP__
#include "backends/platform/psp/psppixelformat.h"
#include "common/bufferedstream.h"
#ifdef STARK_PSP_TRANSITION_DIAGNOSTICS
#include "backends/platform/psp/trace.h"
#include "common/system.h"
#endif
#endif

#include "engines/stark/ui/world/fmvscreen.h"
#include "engines/stark/gfx/driver.h"
#include "engines/stark/gfx/surfacerenderer.h"
#include "engines/stark/gfx/bitmap.h"
#include "engines/stark/services/archiveloader.h"
#include "engines/stark/services/services.h"
#include "engines/stark/services/userinterface.h"
#include "engines/stark/services/settings.h"

namespace Stark {

#if defined(__PSP__) && defined(STARK_PSP_TRANSITION_DIAGNOSTICS)
namespace {
uint32 s_fmvCalls = 0;
uint32 s_fmvTotalFrames = 0;
uint32 s_fmvTotalDecodeMs = 0;
uint32 s_fmvMaxDecodeMs = 0;
} // namespace
#endif

FMVScreen::FMVScreen(Gfx::Driver *gfx, Cursor *cursor) :
		SingleWindowScreen(Screen::kScreenFMV, gfx, cursor) {
	_position = Common::Rect(Gfx::Driver::kOriginalWidth, Gfx::Driver::kOriginalHeight);
	_visible = true;

	_bitmap = _gfx->createBitmap();
	_bitmap->setSamplingFilter(StarkSettings->getImageSamplingFilter());

	_decoder = new Video::BinkDecoder();
	_decoder->setSoundType(Audio::Mixer::kSFXSoundType);

	_surfaceRenderer = _gfx->createSurfaceRenderer();
}

FMVScreen::~FMVScreen() {
	delete _decoder;
	delete _bitmap;
	delete _surfaceRenderer;
}

void FMVScreen::play(const Common::Path &name) {
	Common::SeekableReadStream *stream = nullptr;

	// Play the low-resolution video, if possible
	if (!StarkSettings->getBoolSetting(Settings::kHighFMV) && StarkSettings->hasLowResFMV()) {
		Common::String lowResBaseName = name.baseName();
		lowResBaseName.erase(lowResBaseName.size() - 4);
		lowResBaseName += "_lo_res.bbb";

		Common::Path lowResName(name.getParent().appendComponent(lowResBaseName));

		stream = StarkArchiveLoader->getExternalFile(lowResName, "Global/");
		if (!stream) {
			debug("Could not open %s", lowResName.toString().c_str());
		}
	}

	// Play the original video
	if (!stream) {
		stream = StarkArchiveLoader->getExternalFile(name, "Global/");
	}

	if (!stream) {
		warning("Could not open %s", name.toString().c_str());
		return;
	}

#ifdef __PSP__
	// Bink consumes packet data in small increments. Refill from the Memory
	// Stick in larger chunks than the default PSP filesystem buffer.
	stream = Common::wrapBufferedSeekableReadStream(stream, 64 * 1024, DisposeAfterUse::YES);
#endif
	_decoder->loadStream(stream);
	if (!_decoder->isVideoLoaded()) {
		error("Could not open %s", name.toString().c_str());
	}
	Graphics::PixelFormat format = _bitmap->getBestPixelFormat();
#ifdef __PSP__
	// The GE can upload this format directly. Movies with an alpha plane
	// still need the RGBA output used by the bitmap renderer.
	if (!_decoder->hasAlpha()) {
		format = PSPPixelFormat::convertToScummvmPixelFormat(PSPPixelFormat::Type_5650);
		_decoder->setHalfResolutionOutput(_decoder->getWidth() > 320);
	} else {
		_decoder->setHalfResolutionOutput(false);
	}
#ifdef STARK_PSP_TRANSITION_DIAGNOSTICS
	s_fmvCalls = 0;
	s_fmvTotalFrames = 0;
	s_fmvTotalDecodeMs = 0;
	s_fmvMaxDecodeMs = 0;
#endif
#endif
	_decoder->setOutputPixelFormat(format);
	_decoder->start();
}

void FMVScreen::onGameLoop() {
	if (isPlaying()) {
		if (_decoder->needsUpdate()) {
#ifdef __PSP__
#ifdef STARK_PSP_TRANSITION_DIAGNOSTICS
			const int prevFrame = _decoder->getCurFrame();
			const uint32 t0 = g_system->getMillis();
#endif
			const Graphics::Surface *decodedSurface = _decoder->decodeNextFrameCatchUp(2);
			if (decodedSurface) {
				_bitmap->update(decodedSurface);
			}
#ifdef STARK_PSP_TRANSITION_DIAGNOSTICS
			const uint32 dt = g_system->getMillis() - t0;
			const int newFrame = _decoder->getCurFrame();
			if (newFrame > prevFrame) {
				s_fmvTotalFrames += (uint32)(newFrame - prevFrame);
			}
			++s_fmvCalls;
			s_fmvTotalDecodeMs += dt;
			if (dt > s_fmvMaxDecodeMs) {
				s_fmvMaxDecodeMs = dt;
			}
#endif
#else
			const Graphics::Surface *decodedSurface = _decoder->decodeNextFrame();
			_bitmap->update(decodedSurface);
#endif
		}
	} else {
		stop();
	}
}

void FMVScreen::onRender() {
	_surfaceRenderer->render(_bitmap, Common::Point(0, Gfx::Driver::kTopBorderHeight),
			Gfx::Driver::kGameViewportWidth, Gfx::Driver::kGameViewportHeight);
}

bool FMVScreen::isPlaying() {
	return _decoder->isPlaying() && !_decoder->endOfVideo();
}

void FMVScreen::stop() {
#ifdef __PSP__
#ifdef STARK_PSP_TRANSITION_DIAGNOSTICS
	if (s_fmvCalls > 0) {
		const uint32 skipped = (s_fmvTotalFrames > s_fmvCalls) ? (s_fmvTotalFrames - s_fmvCalls) : 0;
		const uint32 meanMs = s_fmvTotalDecodeMs / s_fmvCalls;
		PspDebugTrace(false, "[STARK-FMV] frames=%u calls=%u skippedConvert=%u meanMs=%u maxMs=%u\n",
		              s_fmvTotalFrames, s_fmvCalls, skipped, meanMs, s_fmvMaxDecodeMs);
	}
#endif
	_decoder->close();
	_bitmap->update(nullptr);
#else
	_decoder->stop();
#endif
	StarkUserInterface->onFMVStopped();
}


} // End of namespace Stark
