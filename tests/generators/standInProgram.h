// A stand-in for mako-fg-host, so that MAKO FG's program way can be tested without MAKO FG: a thread that speaks the protocol
// (framegen/mako/protocol.h) over the socket Kyty hands to a new program, and fails where a test wants it. It takes the place of the child
// launcher in this test program: "starting" the program starts the thread.
#pragma once
#include <functional>
#include <string>

namespace StandInProgram {

enum class Mute { Never, Hello, Open, Frame };

// How the next one behaves.
struct Behaviour {
	bool        in_front = false;       // its first process does not end
	Mute        mute     = Mute::Never; // it gives no answer to this, and to nothing after it but the end
	std::string refuse_open;            // it refuses the context, with this text
	bool        slow_to_close = false;  // it keeps its end of a context until Kyty has gone from the other, or End, or for 5 s
	int         refuse_at     = 0;      // it refuses the request for a frame of this number, counted from 1
	int         end_at        = 0;      // it ends at that request ...
	std::function<void()> then_answer;  // ... and answers it all the same, after this
	std::function<void(int request, bool prime)> before_answer; // it is busy with this before it answers a request; prime: for no frame
	int promises_at = 0; // it answers the request of this number, and its frame never comes
	std::function<void(int request)> before_signal; // ... and, once it has answered, with this before the frame is there
	int slow_at = 0; // it answers the request of this number, and its GPU is done with that frame only at Work; it itself goes on
};
void Prepare(Behaviour behaviour);

// Another program than this one, which the child launcher starts from now on; null: this one again.
class Launched {
public:
	virtual ~Launched()  = default;
	virtual void Spawn()  = 0;
	virtual bool Exited() = 0;
	virtual bool Kill()   = 0; // false: it does not end
};
void Next(Launched* program);

void Work();   // its GPU finishes the frame of `slow_at`
void End();    // it ends by itself, now
bool Ended();  // waits for its end, at most 5 s
bool Waited(); // Kyty waited for a slow one to close
bool Killed(); // its first process was
void Leave();  // after Ended: the next test starts anew

} // namespace StandInProgram
