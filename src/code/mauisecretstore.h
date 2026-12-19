/*
 * Copyright (C) 2026 Nitrux Latinoamericana S.C.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published
 * by the Free Software Foundation, either version 2.1 or version 3.
 */

#pragma once

#include <QObject>
#include <QQueue>
#include <functional>
#include <memory>

struct _GCancellable;
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include "accounts_export.h"

/**
 * @brief Shared Secret Service storage for MauiKit applications.
 *
 * Account metadata belongs in the application or MauiKit account database;
 * passwords, tokens, and other secret values belong here.
 */
class ACCOUNTS_EXPORT MauiSecretStore : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)

public:
    static MauiSecretStore *instance();

    bool available() const;

    /** Stores a secret using the shared MauiKit schema. */
    Q_INVOKABLE bool save(const QString &application,
                          const QString &kind,
                          const QVariantMap &attributes,
                          const QString &secret,
                          const QString &label = QString());

    /** Returns found, secret, and matching attributes for one credential. */
    Q_INVOKABLE QVariantMap find(const QString &application,
                                 const QString &kind,
                                 const QVariantMap &attributes) const;

    /** Returns all matching credentials, including their secret values. */
    Q_INVOKABLE QVariantList findAll(const QString &application,
                                     const QString &kind,
                                     const QVariantMap &attributes = QVariantMap()) const;

    /** Removes credentials matching the shared schema attributes. */
    Q_INVOKABLE bool remove(const QString &application,
                            const QString &kind,
                            const QVariantMap &attributes);

    /**
     * Imports entries from an application-specific legacy libsecret schema,
     * copying its attributes into the shared MauiKit schema.
     */
    bool migrateLegacy(const QString &legacySchema,
                       const QStringList &legacyAttributes,
                       const QString &application,
                       const QString &kind);

    /** Async methods return a request ID, or zero when the queue is full. */
    Q_INVOKABLE quint64 findAsync(const QString &application, const QString &kind, const QVariantMap &attributes);
    Q_INVOKABLE quint64 findAllAsync(const QString &application, const QString &kind, const QVariantMap &attributes = QVariantMap());
    // Metadata queries never unlock items or load secret values.
    Q_INVOKABLE quint64 findMetadataAsync(const QString &application, const QString &kind, const QVariantMap &attributes = QVariantMap());
    Q_INVOKABLE quint64 saveAsync(const QString &application, const QString &kind, const QVariantMap &attributes, const QString &secret, const QString &label = QString());
    Q_INVOKABLE quint64 removeAsync(const QString &application, const QString &kind, const QVariantMap &attributes);

Q_SIGNALS:
    void requestFinished(quint64 requestId, const QVariant &result);
    void credentialsChanged(const QString &application, const QString &kind, const QVariantMap &attributes);

private:
    friend class MauiAccounts;
    using Cancellation = std::shared_ptr<_GCancellable>;
    static Cancellation makeCancellation();
    static void cancel(const Cancellation &cancellation);
    Cancellation m_activeCancellation;
    static QVariantList findAllImpl(const QString &application, const QString &kind, const QVariantMap &attributes, bool loadSecrets, _GCancellable *cancellation = nullptr);
    static bool saveImpl(const QString &application, const QString &kind, const QVariantMap &attributes, const QString &secret, const QString &label, _GCancellable *cancellation = nullptr);
    static bool removeImpl(const QString &application, const QString &kind, const QVariantMap &attributes, _GCancellable *cancellation = nullptr);
    quint64 enqueue(std::function<QVariant(_GCancellable *)> operation, std::function<void(const QVariant &)> completion = nullptr);
    void startNextRequest();
    struct Request {
        quint64 id;
        std::function<QVariant(_GCancellable *)> operation;
        std::function<void(const QVariant &)> completion;
    };
    QQueue<Request> m_requests;
    quint64 m_nextRequest = 0;
    bool m_requestRunning = false;
    bool m_shuttingDown = false;
    explicit MauiSecretStore(QObject *parent = nullptr);
    ~MauiSecretStore() override;

    QVariantList findLegacy(const QString &schemaName,
                            const QStringList &attributeNames) const;
    bool removeLegacy(const QString &schemaName,
                      const QStringList &attributeNames,
                      const QVariantMap &attributes) const;
};
