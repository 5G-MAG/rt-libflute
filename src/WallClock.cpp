// libflute - FLUTE/ALC library
//
// Copyright (C) 2026 5G-MAG Association
//
// Licensed under the License terms and conditions for use, reproduction, and
// distribution of 5G-MAG software (the “License”).  You may not use this file
// except in compliance with the License.  You may obtain a copy of the License at
// https://www.5g-mag.com/reference-tools.  Unless required by applicable law or
// agreed to in writing, software distributed under the License is distributed on
// an “AS IS” BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express
// or implied.
//
// See the License for the specific language governing permissions and limitations
// under the License.
//
#include "WallClock.h"

#include <atomic>
#include <memory>
#include <mutex>

namespace {
  // The installed source, and whether there is one. The flag keeps the common case, the host clock, free of the lock: the
  // Receiver reads the time for every packet.
  std::mutex g_source_mutex;
  std::shared_ptr<const LibFlute::WallClock::source_t> g_source;
  std::atomic<bool> g_has_source{false};
}

namespace LibFlute {

auto WallClock::set_source(source_t source) -> void
{
  const std::lock_guard<std::mutex> lock(g_source_mutex);
  if (source) {
    g_source = std::make_shared<const source_t>(std::move(source));
    g_has_source = true;
  } else {
    g_has_source = false;
    g_source.reset();
  }
}

auto WallClock::now() -> time_point
{
  if (!g_has_source.load()) {
    return std::chrono::system_clock::now();
  }
  std::shared_ptr<const source_t> source;
  {
    const std::lock_guard<std::mutex> lock(g_source_mutex);
    source = g_source;
  }
  // Outside the lock: the source may take time, and may itself call into the library.
  return source ? (*source)() : std::chrono::system_clock::now();
}

auto WallClock::ntp_seconds_now() -> uint64_t
{
  return std::chrono::duration_cast<std::chrono::seconds>(now().time_since_epoch()).count() + unix_to_ntp_offset;
}

auto WallClock::unix_seconds_now() -> std::time_t
{
  return std::chrono::system_clock::to_time_t(now());
}

} // namespace LibFlute
