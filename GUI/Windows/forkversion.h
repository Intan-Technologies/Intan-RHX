//------------------------------------------------------------------------------
//
//  Intan Technologies RHX Data Acquisition Software
//  Version 3.5.2
//
//  Copyright (c) 2020-2026 Intan Technologies
//
//  This file is part of the Intan Technologies RHX Data Acquisition Software.
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published
//  by the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <https://www.gnu.org/licenses/>.
//
//  This software is provided 'as-is', without any express or implied warranty.
//  In no event will the authors be held liable for any damages arising from
//  the use of this software.
//
//  See <https://www.intantech.com> for documentation and product information.
//
//------------------------------------------------------------------------------

#ifndef FORKVERSION_H
#define FORKVERSION_H

// Version of this local fork, shown in the main window title bar.
// This is independent of the upstream Intan version (SoftwareVersion in rhxglobals.h),
// which is written into saved data and settings files and must not be changed here.
//
// Bump rules (see "Fork versioning" in CLAUDE.md):
//   major - only when the user explicitly asks
//   minor - new features or behavior changes (resets patch to 0)
//   patch - bug fixes and cosmetic/aesthetic changes
#define FORK_VERSION_MAJOR 2
#define FORK_VERSION_MINOR 1
#define FORK_VERSION_PATCH 0

#define FORK_VERSION_STR_HELPER(x) #x
#define FORK_VERSION_STR(x) FORK_VERSION_STR_HELPER(x)
#define FORK_VERSION_STRING FORK_VERSION_STR(FORK_VERSION_MAJOR) "." FORK_VERSION_STR(FORK_VERSION_MINOR) "." FORK_VERSION_STR(FORK_VERSION_PATCH)

#endif // FORKVERSION_H
