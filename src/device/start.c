/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
/*
 * First object of boingtooth.device. The file is not an executable: if
 * somebody runs it, the entry point returns -1 at once.
 */

int __attribute__((no_reorder)) _start(void)
{
    return -1;
}

int __start(void) __attribute__((alias("_start")));
