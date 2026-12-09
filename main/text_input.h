#ifndef READER_TEXT_INPUT_H_
#define READER_TEXT_INPUT_H_

#include <string>

// On-screen keyboard driven by three buttons:
//   UP / DOWN click   previous / next key
//   OK click          press the highlighted key
//   OK hold           next row
//   UP hold           cancel
// Latin and Ukrainian layouts; text is in the font's one-byte glyphs, so
// Cyrillic comes back as Windows-1251. `cyrillic` picks the starting layout.
// Returns false if the user picked CANCEL.
bool TextInput(const char* title, const char* prompt, std::string* text, bool cyrillic = false);

#endif  // READER_TEXT_INPUT_H_
