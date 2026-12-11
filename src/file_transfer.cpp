#include "file_transfer.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUuid>
#include <map>

namespace {
constexpr std::size_t MaximumReceivers = 8;
constexpr int MaximumEncodedName = 344;
constexpr int MaximumEncodedFile = 349528;
constexpr int MaximumEncodedChunk = ((FileTransfer::ChunkSize + 2) / 3) * 4;

bool safeName(const QString &name)
{
    if (name.isEmpty() || name == "." || name == ".." || name.toUtf8().size() > 255)
        return false;
    for (QChar c : name) {
        if (c == '/' || c == '\\' || c.unicode() < 32 || c.unicode() == 127)
            return false;
    }
    return true;
}

bool identifier(const QString &value, int maximum)
{
    if (value.isEmpty() || value.size() > maximum) return false;
    for (QChar c : value) {
        ushort n = c.unicode();
        if (!((n >= 'a' && n <= 'z') || (n >= 'A' && n <= 'Z') ||
              (n >= '0' && n <= '9') || n == '_' || n == '-')) return false;
    }
    return true;
}

bool strictBase64(const QByteArray &encoded, int maximum, QByteArray &decoded)
{
    if (encoded.size() > maximum) return false;
    decoded = QByteArray::fromBase64(encoded);
    return decoded.toBase64() == encoded;
}

bool decodeName(const QByteArray &encoded, QString &name)
{
    QByteArray bytes;
    if (!strictBase64(encoded, MaximumEncodedName, bytes)) return false;
    name = QString::fromUtf8(bytes);
    return name.toUtf8() == bytes && safeName(name);
}

bool validDigest(const QByteArray &digest)
{
    if (digest.size() != 64) return false;
    for (char c : digest)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

QString newPath(const QString &directory, const QString &name, QString &error)
{
    if (!QDir().mkpath(directory)) {
        error = "Cannot create receive directory.";
        return {};
    }
    // The UUID prefix preserves existing files even when original names repeat.
    const QString prefix = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return QDir(directory).absoluteFilePath(prefix + "_" + name.left(60));
}

QString transferKey(const QString &sender, const QString &id)
{
    return sender + '\t' + id;
}
}

bool FileTransfer::inspectFile(const QString &path, Descriptor &info, QString &error)
{
    error.clear();
    info = Descriptor{};
    const QFileInfo details(path);
    if (!details.isFile() || !safeName(details.fileName())) {
        error = "Select a regular file with a valid name.";
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = "Cannot open file: " + file.errorString();
        return false;
    }
    const qint64 expected = file.size();
    if (expected < 0 || expected > MaximumFileSize) {
        error = "File limit is 256 KiB.";
        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 count = 0;
    while (!file.atEnd()) {
        const QByteArray data = file.read(ChunkSize);
        if (data.isEmpty() || file.error() != QFileDevice::NoError) {
            error = "Could not read the complete source file.";
            return false;
        }
        count += data.size();
        if (count > MaximumFileSize) {
            error = "File grew beyond the 256 KiB limit.";
            return false;
        }
        hash.addData(data);
    }
    if (count != expected || file.size() != expected) {
        error = "File changed while calculating SHA-256. Select it again.";
        return false;
    }
    info.name = details.fileName();
    info.size = count;
    info.sha256 = hash.result().toHex();
    return true;
}

QByteArray FileTransfer::encodeFile(const QString &path, QString &error)
{
    error.clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = "Cannot open file: " + file.errorString();
        return {};
    }
    if (file.size() > MaximumFileSize) {
        error = "File limit is 256 KiB.";
        return {};
    }
    const QString name = QFileInfo(path).fileName();
    if (!safeName(name)) {
        error = "Invalid file name.";
        return {};
    }
    QByteArray data = file.read(MaximumFileSize + 1);
    if (file.error() != QFileDevice::NoError || data.size() > MaximumFileSize || !file.atEnd()) {
        error = "Read failed or file grew beyond limit.";
        return {};
    }
    return "FILE\t" + name.toUtf8().toBase64() + '\t' + data.toBase64();
}

QString FileTransfer::saveFile(const QByteArray &encodedName, const QByteArray &encodedData,
                               const QString &directory, QString &error)
{
    error.clear();
    QString name;
    QByteArray data;
    if (!decodeName(encodedName, name)) {
        error = "Invalid file name or base64 encoding.";
        return {};
    }
    if (!strictBase64(encodedData, MaximumEncodedFile, data)) {
        error = "Invalid base64 encoding.";
        return {};
    }
    if (data.size() > MaximumFileSize) {
        error = "File limit is 256 KiB.";
        return {};
    }
    QString path = newPath(directory, name, error);
    if (path.isEmpty()) return {};
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        error = "Could not save received file.";
        return {};
    }
    return path;
}

struct FileTransfer::Receiver::Impl {
    struct Pending {
        QString sender;
        QString name;
        QString path;
        qint64 total = 0;
        qint64 received = 0;
        int nextSequence = 0;
        QByteArray expectedHash;
        QCryptographicHash hash{QCryptographicHash::Sha256};
        QSaveFile file;

        ~Pending() { if (file.isOpen()) file.cancelWriting(); }
    };
    QString directory;
    std::map<QString, std::unique_ptr<Pending>> pending;
};

FileTransfer::Receiver::Receiver(const QString &directory) : impl(new Impl)
{
    impl->directory = directory;
}

FileTransfer::Receiver::~Receiver() = default;

bool FileTransfer::Receiver::begin(const QString &sender, const QString &id,
                                  const QByteArray &name64, qint64 total,
                                  const QByteArray &sha256, QString &error)
{
    error.clear();
    if (!identifier(sender, 24) || !identifier(id, 40)) {
        error = "Invalid sender or transfer id.";
        return false;
    }
    const QString key = transferKey(sender, id);
    if (impl->pending.count(key)) {
        error = "Transfer id is already active.";
        return false;
    }
    if (impl->pending.size() >= MaximumReceivers) {
        error = "Too many simultaneous incoming files.";
        return false;
    }
    QString name;
    if (!decodeName(name64, name) || total < 0 || total > MaximumFileSize || !validDigest(sha256)) {
        error = "Invalid file metadata, size or SHA-256.";
        return false;
    }
    QString path = newPath(impl->directory, name, error);
    if (path.isEmpty()) return false;
    std::unique_ptr<Impl::Pending> incoming(new Impl::Pending);
    incoming->file.setFileName(path);
    incoming->file.setDirectWriteFallback(false);
    if (!incoming->file.open(QIODevice::WriteOnly)) {
        error = "Cannot open receive file: " + incoming->file.errorString();
        return false;
    }
    incoming->sender = sender;
    incoming->name = name;
    incoming->path = path;
    incoming->total = total;
    incoming->expectedHash = sha256;
    impl->pending.emplace(key, std::move(incoming));
    return true;
}

bool FileTransfer::Receiver::chunk(const QString &sender, const QString &id, int sequence,
                                  const QByteArray &data64, QString &error)
{
    error.clear();
    const QString key = transferKey(sender, id);
    auto it = impl->pending.find(key);
    if (it == impl->pending.end()) {
        error = "No active incoming transfer.";
        return false;
    }
    auto &incoming = *it->second;
    QByteArray data;
    if (sequence != incoming.nextSequence || !strictBase64(data64, MaximumEncodedChunk, data) ||
        data.isEmpty() || data.size() > ChunkSize || incoming.received + data.size() > incoming.total) {
        error = "Invalid chunk order, encoding or size.";
        impl->pending.erase(it);
        return false;
    }
    if (incoming.file.write(data) != data.size()) {
        error = "Could not write incoming data.";
        impl->pending.erase(it);
        return false;
    }
    incoming.hash.addData(data);
    incoming.received += data.size();
    ++incoming.nextSequence;
    return true;
}

QString FileTransfer::Receiver::finish(const QString &sender, const QString &id, QString &error)
{
    error.clear();
    auto it = impl->pending.find(transferKey(sender, id));
    if (it == impl->pending.end()) {
        error = "No active incoming transfer.";
        return {};
    }
    auto &incoming = *it->second;
    QString saved;
    if (incoming.received != incoming.total) error = "Incomplete file: received size differs.";
    else if (incoming.hash.result().toHex() != incoming.expectedHash) error = "SHA-256 mismatch: file discarded.";
    else if (!incoming.file.commit()) error = "Could not commit received file.";
    else saved = incoming.path;
    impl->pending.erase(it);
    return saved;
}

FileTransfer::Progress FileTransfer::Receiver::progress(const QString &sender, const QString &id) const
{
    auto it = impl->pending.find(transferKey(sender, id));
    if (it == impl->pending.end()) return {};
    const auto &incoming = *it->second;
    return {incoming.name, incoming.received, incoming.total};
}

void FileTransfer::Receiver::cancel(const QString &sender, const QString &id)
{
    impl->pending.erase(transferKey(sender, id));
}

void FileTransfer::Receiver::cancelSender(const QString &sender)
{
    for (auto it = impl->pending.begin(); it != impl->pending.end();) {
        if (it->second->sender == sender) it = impl->pending.erase(it);
        else ++it;
    }
}

void FileTransfer::Receiver::clear()
{
    impl->pending.clear();
}

void FileTransfer::Receiver::setDirectory(const QString &directory)
{
    // Existing transfers keep their already-open paths; only future begin calls use this folder.
    impl->directory = directory;
}
