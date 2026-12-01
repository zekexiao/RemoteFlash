#pragma once

#include <QByteArray>
#include <QString>
#include <QtQml/qqmlregistration.h>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace remoteflash::secret {

inline QString protect(const QString& plain) {
    if (plain.isEmpty())
        return {};
#ifdef Q_OS_WIN
    const QByteArray in = plain.toUtf8();
    DATA_BLOB input{static_cast<DWORD>(in.size()), reinterpret_cast<BYTE*>(const_cast<char*>(in.data()))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, 0, &output))
        return {};
    const QByteArray encoded =
        QByteArray(reinterpret_cast<const char*>(output.pbData), static_cast<int>(output.cbData)).toBase64();
    LocalFree(output.pbData);
    return QStringLiteral("dpapi:") + QString::fromLatin1(encoded);
#else
    return plain;
#endif
}

inline QString unprotect(const QString& stored) {
    static const QString prefix = QStringLiteral("dpapi:");
    if (!stored.startsWith(prefix))
        return stored;
#ifdef Q_OS_WIN
    const QByteArray encoded = QByteArray::fromBase64(stored.mid(prefix.size()).toLatin1());
    DATA_BLOB input{static_cast<DWORD>(encoded.size()), reinterpret_cast<BYTE*>(const_cast<char*>(encoded.data()))};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, 0, &output))
        return {};
    const QString plain =
        QString::fromUtf8(reinterpret_cast<const char*>(output.pbData), static_cast<int>(output.cbData));
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return plain;
#else
    return {};
#endif
}

}  // namespace remoteflash::secret

class SecretStore : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    explicit SecretStore(QObject* parent = nullptr) : QObject(parent) {}
    Q_INVOKABLE QString protect(const QString& plain) { return remoteflash::secret::protect(plain); }
    Q_INVOKABLE QString unprotect(const QString& stored) { return remoteflash::secret::unprotect(stored); }
};
