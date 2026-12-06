#pragma once
namespace kp { class Radio; }

// Find the T3U Plus, switch it to USB 3 if necessary, and open the receiver.
// Runs on the connection thread. Throws with a message suitable for the window.
void open_adapter(kp::Radio &radio);
