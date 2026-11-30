#pragma once

#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "live.h"

namespace democue::daemon {

// design.md 8.6: waits until the condition holds on the current scene, first at the call, or until
// the timeout or stop; data matches schemas/wait-change.json. A timeout is satisfied=false, ok.
proto::Reply wait_change(const proto::WaitChangeArgs& args, const Live& live);

// design.md 8.7: waits until the speech has ended, or until the timeout or stop; data matches
// schemas/wait-speech-end.json.
proto::Reply wait_speech_end(const proto::WaitSpeechEndArgs& args, const Live& live);

}  // namespace democue::daemon
