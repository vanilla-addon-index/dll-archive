#pragma once

// Installs the core lifecycle hooks. Call after the modules' install() so the
// shared per-frame hook knows which modules are active.
bool scripts_install();
