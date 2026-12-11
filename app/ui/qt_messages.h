// Qt's own messages in the backend's log.
#pragma once

// Sends Qt's messages to the backend's log. The first call needs the interpreter lock; a program
// that installs another message handler afterwards can call it again.
void logQtMessagesToBackend();
