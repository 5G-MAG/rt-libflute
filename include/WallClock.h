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
#pragma once
#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>

namespace LibFlute {

  /**
   *  The wallclock that the library reads.
   *
   *  Everything in the library that depends on the time of day (the Expires of an FDT Instance a Transmitter writes, the
   *  expiry of an FDT Instance a Receiver holds, the time a File was first received) reads it here, and not from the host
   *  clock directly. By default this is std::chrono::system_clock. An application that keeps a synchronised wallclock, as
   *  an MBS Client does (TS 26.502 clause 4.2.7: the MBS Client "is required to be time-synchronized with the 5G System ...
   *  with a precision of at least ±1s"), installs it with set_source(), so that a host clock that is out by more than that
   *  does not make a valid FDT Instance expire early or an expired one stay in use.
   *
   *  The source is one for the process: every Receiver, Transmitter and FileDeliveryTable reads it. set_source() may be
   *  called at any time and from any thread; a Receiver or Transmitter that is running reads the new source from its next
   *  check. The source is called outside any lock of the library and must be safe to call from any thread.
   */
  class WallClock {
    public:
      using time_point = std::chrono::system_clock::time_point;
      using source_t = std::function<time_point()>;

      /** Seconds from the NTP epoch (1 January 1900) to the Unix epoch (1 January 1970). */
      static constexpr uint64_t unix_to_ntp_offset = 2'208'988'800;

      /**
       *  Install the source of the wallclock.
       *
       *  @param source The function that returns the current UTC date and time. An empty function (the default
       *                constructed std::function) restores the host clock.
       */
      static void set_source(source_t source);

      /**
       *  Restore the host clock, std::chrono::system_clock.
       */
      static void reset_source() { set_source(nullptr); }

      /**
       *  The current UTC date and time on the installed source.
       */
      static time_point now();

      /**
       *  The current time in whole seconds since the NTP epoch, the base that the Expires attributes of an FDT Instance
       *  use.
       */
      static uint64_t ntp_seconds_now();

      /**
       *  The current time as a time_t, in whole seconds since the Unix epoch.
       */
      static std::time_t unix_seconds_now();
  };

} // namespace LibFlute
