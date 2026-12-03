// The window's side of app.host: the Trash and the standard folders through Qt,
// and Qt's own messages in the backend's log.
#pragma once

// Hands the Qt implementations to the embedded backend. Call once with the interpreter lock held,
// before any backend module that needs them is used.
void provideHostServices();

// Sends Qt's own messages to the backend's log. provideHostServices does this once; a program that
// installs another message handler afterwards can call it again.
void logQtMessagesToBackend();
