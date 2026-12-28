#pragma once
#include <mfmediaengine.h>

#include <string>

#include "util.h"

// Gives the media engine a video that never ends. The file's compressed frames are sent
// again and again with ever-increasing times, so the decoder never stops at the loop
// point. Sound is left out completely. The file is opened for reading only.
ComPtr<IMFMediaEngineExtension> MakeLoopingSource(const std::wstring& path);
