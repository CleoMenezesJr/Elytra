/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Assertions.h>
#include <UI/Qt/RemoteViewHost.h>

namespace Ladybird {

static RemoteViewHost* s_the = nullptr;

RemoteViewHost& RemoteViewHost::the()
{
    VERIFY(s_the);
    return *s_the;
}

RemoteViewHost::RemoteViewHost()
{
    VERIFY(!s_the);
    s_the = this;
}

RemoteViewHost::~RemoteViewHost()
{
    s_the = nullptr;
}

}
