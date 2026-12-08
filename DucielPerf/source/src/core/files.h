#pragma once

#include "embedded.h"

const EmbeddedFile *findEmbeddedFile(const char *path);
// Game paths equal, ignoring case and / vs \.
bool filePathEquals(const char *a, const char *b);
bool files_install();
