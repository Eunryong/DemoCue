#pragma once

#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "live.h"

namespace democue::daemon {

// design.md 8.7: waits until the speech has ended, or until the timeout or stop; data matches
// schemas/wait-speech-end.json.
proto::Reply wait_speech_end(const proto::WaitSpeechEndArgs& args, const Live& live);

}  // namespace democue::daemon
