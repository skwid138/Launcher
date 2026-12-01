#pragma once
#include "Arduino.h"
#include <vector>
extern std::vector<std::string> g_errors;
void displayRedStripe(const String &text);
void displayMsg(String txt, bool waitKeyPress = false);
void displayError(String txt, bool waitKeyPress = false);
void progressHandler(size_t progress, size_t total);
