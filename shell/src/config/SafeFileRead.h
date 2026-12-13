#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

namespace Ravel {

enum class ReadFileStatus {
    Ok,
    NotFound,
    NotRegularFile,
    TooLarge,
    IoError,
};

struct ReadFileResult {
    ReadFileStatus status { ReadFileStatus::NotFound };
    QString content;
    QByteArray rawBytes;
    QString error;
};

// Opens target non-blocking, verifies S_ISREG on the open fd (rejecting FIFOs,
// character/block devices, sockets, and directories without ever blocking), and
// performs a strictly bounded read up to maxBytes bytes.
ReadFileResult readRegularFileUtf8(QString const& path, qint64 maxBytes);

}
