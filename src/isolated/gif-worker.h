// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "gif-protocol.h"

#include <QFile>

namespace HolonightImages::Isolation {
int serveGif(QFile& input, QFile& output, const std::function<QByteArray(QFile&, qint64)>& read);
}  // namespace HolonightImages::Isolation
