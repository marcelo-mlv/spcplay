// Native (Linux) export backend: WAV files written directly, other formats
// and MP4 video through an ffmpeg subprocess.
#pragma once

#include <atomic>
#include <functional>
#include <string>

#include "exporter.h"

using ExportProgress = std::function<void(float progress, const std::string& message)>;

// Runs the export synchronously. For AllChannels, out_path is a path prefix and
// files are written as "<out_path> - master.wav", "<out_path> - ch1.wav", ...
bool export_native(ExportJob job, const std::string& out_path, const ExportProgress& report,
                   const std::atomic<bool>& cancel, std::string* result);
const char* export_ext(AudioFormat f);
bool export_has_ffmpeg();
