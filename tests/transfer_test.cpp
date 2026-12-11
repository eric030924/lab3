#include "file_transfer.h"
#include <QCoreApplication>
#include <QFile>
#include <QDir>
#include <QTemporaryDir>
#include <QDebug>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir temporary;
    if (!temporary.isValid()) return 1;
    QString error;
    auto verify = [](bool ok, const char *name) {
        if (!ok) qFatal("FAIL %s", name);
        qInfo("PASS %s", name);
    };
    const QString original = temporary.filePath(QString::fromUtf8("한글 binary.bin"));
    const QByteArray data("data\0binary\xff\n", 13);
    QFile file(original);
    verify(file.open(QIODevice::WriteOnly), "create fixture");
    verify(file.write(data) == data.size(), "write fixture");
    file.close();
    auto record = FileTransfer::encodeFile(original, error).split('\t');
    verify(record.size() == 3 && record[0] == "FILE", "encode frame interface");
    const QString output = temporary.filePath("received");
    QString saved = FileTransfer::saveFile(record[1], record[2], output, error);
    QFile received(saved);
    verify(!saved.isEmpty() && received.open(QIODevice::ReadOnly) && received.readAll() == data, "binary UTF-8 filename roundtrip");
    const QString second = FileTransfer::saveFile(record[1], record[2], output, error);
    verify(!second.isEmpty() && second != saved, "duplicate names preserve previous file");
    verify(FileTransfer::saveFile(QByteArray("../escape").toBase64(), "", output, error).isEmpty(), "path traversal name refused");
    verify(FileTransfer::saveFile("YQ==", "bad-data", output, error).isEmpty(), "invalid base64 refused");
    verify(!FileTransfer::saveFile(QByteArray("empty.txt").toBase64(), "", output, error).isEmpty(), "empty file accepted");
    verify(FileTransfer::encodeFile(temporary.filePath("missing"), error).isEmpty(), "missing source refused");
    QFile large(temporary.filePath("large.bin"));
    verify(large.open(QIODevice::WriteOnly) && large.resize(256 * 1024 + 1), "create size boundary");
    large.close();
    verify(FileTransfer::encodeFile(large.fileName(), error).isEmpty(), "oversized source refused");
    qInfo("TRANSFER ALL CHECKS PASSED");
    return 0;
}
