#ifndef READER_APPS_H_
#define READER_APPS_H_

#include <string>

enum class ReadMode {
    kPages = 0,
    kSpeed,
    kExit,
};

// Each app returns when the user backs out. Reading apps return the mode the
// user asked to switch to, so a book can flip between page and speed reading
// while keeping its position.
ReadMode RunReaderApp(const std::string& path);
ReadMode RunRsvpApp(const std::string& path);
void RunWifiApp();
void RunUploadApp();
void RunTeaApp();     // tea/tea_app.cc
void RunKalahaApp();  // kalaha/kalaha_app.cc
void RunRoutesApp();  // routes/routes_app.cc
void RunCardsApp();   // cards/cards_app.cc

#endif  // READER_APPS_H_
