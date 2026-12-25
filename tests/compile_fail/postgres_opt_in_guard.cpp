// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

// Must fail to compile when TESSERA_HAS_POSTGRES is NOT defined (opt-in guard).
#include "tessera/driver/postgres_driver.hpp"

int main() { return 0; }
