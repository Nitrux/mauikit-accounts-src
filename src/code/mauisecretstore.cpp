#include "mauisecretstore.h"

#include <QDebug>
#include <QCoreApplication>
#include <QFutureWatcher>
#include <QtConcurrent>
#include <QRegularExpression>
#include <QVector>

#ifdef signals
#pragma push_macro("signals")
#undef signals
#define MAUI_ACCOUNTS_RESTORE_QT_SIGNALS
#endif
extern "C" {
#include <libsecret/secret.h>
}
#ifdef MAUI_ACCOUNTS_RESTORE_QT_SIGNALS
#pragma pop_macro("signals")
#undef MAUI_ACCOUNTS_RESTORE_QT_SIGNALS
#endif

namespace
{
const QStringList sharedAttributes = {
    QStringLiteral("application"),
    QStringLiteral("kind"),
    QStringLiteral("host"),
    QStringLiteral("username"),
    QStringLiteral("protocol"),
    QStringLiteral("address"),
    QStringLiteral("resource")
};

const SecretSchema *sharedSchema()
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    static const SecretSchema schema = {
        "org.maui.accounts.credentials",
        SECRET_SCHEMA_NONE,
        {
            { "application", SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "kind",        SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "host",        SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "username",    SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "protocol",    SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "address",     SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "resource",    SECRET_SCHEMA_ATTRIBUTE_STRING },
            { nullptr,       SECRET_SCHEMA_ATTRIBUTE_STRING }
        }
    };
#pragma GCC diagnostic pop

    return &schema;
}

bool validValue(const QString &value)
{
    return !value.contains(QChar(0))
        && !value.contains(QRegularExpression(QStringLiteral("[\\x00-\\x1F\\x7F]")));
}

bool validAttributes(const QVariantMap &attributes, bool requireIdentity)
{
    for (auto it = attributes.constBegin(); it != attributes.constEnd(); ++it) {
        if (!sharedAttributes.contains(it.key()) || !validValue(it.value().toString()))
            return false;
    }

    if (requireIdentity)
        return !attributes.value(QStringLiteral("application")).toString().isEmpty()
            && !attributes.value(QStringLiteral("kind")).toString().isEmpty();

    return true;
}

GHashTable *attributeTable(const QVariantMap &attributes)
{
    auto *table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    for (auto it = attributes.constBegin(); it != attributes.constEnd(); ++it) {
        const auto key = it.key().toUtf8();
        const auto value = it.value().toString().toUtf8();
        g_hash_table_insert(table, g_strdup(key.constData()), g_strdup(value.constData()));
    }
    return table;
}

QVariantMap attributesFromItem(GHashTable *attributes)
{
    QVariantMap result;
    if (!attributes)
        return result;

    GHashTableIter iterator;
    gpointer key = nullptr;
    gpointer value = nullptr;
    g_hash_table_iter_init(&iterator, attributes);
    while (g_hash_table_iter_next(&iterator, &key, &value)) {
        result[QString::fromUtf8(static_cast<const char *>(key))] = QString::fromUtf8(static_cast<const char *>(value));
    }
    return result;
}

SecretSchema legacySchema(const QString &name, const QStringList &attributeNames, QVector<QByteArray> *names)
{
    SecretSchema schema = {};
    names->reserve(attributeNames.size() + 1);
    names->append(name.toUtf8());
    schema.name = names->first().constData();

    for (int i = 0; i < attributeNames.size() && i < 31; ++i) {
        names->append(attributeNames.at(i).toUtf8());
        schema.attributes[i].name = names->last().constData();
        schema.attributes[i].type = SECRET_SCHEMA_ATTRIBUTE_STRING;
    }

    return schema;
}

QString credentialLabel(const QString &application, const QString &kind, const QVariantMap &attributes)
{
    const auto identity = attributes.value(QStringLiteral("resource"), attributes.value(QStringLiteral("host"))).toString();
    const auto username = attributes.value(QStringLiteral("username")).toString();
    return QStringLiteral("%1 %2: %3%4").arg(application, kind, username.isEmpty() ? QString() : username + QStringLiteral(" @ "), identity);
}
}

MauiSecretStore *MauiSecretStore::instance()
{
    static MauiSecretStore store;
    return &store;
}

MauiSecretStore::MauiSecretStore(QObject *parent)
    : QObject(parent)
{
    if (auto *app = QCoreApplication::instance())
        connect(app, &QCoreApplication::aboutToQuit, this, [this]() {
            m_shuttingDown = true;
            m_requests.clear();
            cancel(m_activeCancellation);
        });
}

MauiSecretStore::Cancellation MauiSecretStore::makeCancellation()
{
    return {g_cancellable_new(), [](GCancellable *cancellation) { g_object_unref(cancellation); }};
}

void MauiSecretStore::cancel(const Cancellation &cancellation)
{
    if (cancellation)
        g_cancellable_cancel(cancellation.get());
}

MauiSecretStore::~MauiSecretStore()
{
    cancel(m_activeCancellation);
}

bool MauiSecretStore::available() const
{
    GError *error = nullptr;
    auto *service = secret_service_get_sync(SECRET_SERVICE_NONE, nullptr, &error);
    if (error) {
        g_error_free(error);
        return false;
    }

    if (!service)
        return false;

    g_object_unref(service);
    return true;
}

bool MauiSecretStore::saveImpl(const QString &application,
                           const QString &kind,
                           const QVariantMap &attributes,
                           const QString &secret,
                           const QString &label, GCancellable *cancellation)
{
    QVariantMap storedAttributes = attributes;
    storedAttributes.insert(QStringLiteral("application"), application);
    storedAttributes.insert(QStringLiteral("kind"), kind);
    if (!validAttributes(storedAttributes, true) || !validValue(secret))
        return false;

    GError *error = nullptr;
    auto *service = secret_service_get_sync(SECRET_SERVICE_NONE, cancellation, &error);
    if (!service) {
        if (error)
            g_error_free(error);
        return false;
    }

    auto *attributesTable = attributeTable(storedAttributes);
    auto *value = secret_value_new(secret.toUtf8().constData(), -1, "text/plain");
    const auto itemLabel = label.isEmpty() ? credentialLabel(application, kind, attributes) : label;
    const bool result = secret_service_store_sync(service,
                                                  sharedSchema(),
                                                  attributesTable,
                                                  SECRET_COLLECTION_DEFAULT,
                                                  itemLabel.toUtf8().constData(),
                                                  value,
                                                  cancellation,
                                                  &error);

    secret_value_unref(value);
    g_hash_table_unref(attributesTable);
    g_object_unref(service);

    if (error) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            qWarning() << "MauiSecretStore::save:" << error->message;
        g_error_free(error);
        return false;
    }

    return result;
}

QVariantList MauiSecretStore::findAllImpl(const QString &application,
                                      const QString &kind,
                                      const QVariantMap &attributes, bool loadSecrets, GCancellable *cancellation)
{
    QVariantMap searchAttributes = attributes;
    searchAttributes.insert(QStringLiteral("application"), application);
    searchAttributes.insert(QStringLiteral("kind"), kind);
    if (!validAttributes(searchAttributes, true))
        return {};

    GError *error = nullptr;
    auto *service = secret_service_get_sync(SECRET_SERVICE_NONE, cancellation, &error);
    if (!service) {
        if (error)
            g_error_free(error);
        return {};
    }

    auto *attributesTable = attributeTable(searchAttributes);
    auto *items = secret_service_search_sync(service,
                                             sharedSchema(),
                                             attributesTable,
                                             static_cast<SecretSearchFlags>(loadSecrets ? (SECRET_SEARCH_ALL | SECRET_SEARCH_UNLOCK | SECRET_SEARCH_LOAD_SECRETS) : SECRET_SEARCH_ALL),
                                             cancellation,
                                             &error);
    g_hash_table_unref(attributesTable);

    QVariantList result;
    if (error) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            qWarning() << "MauiSecretStore::findAll:" << error->message;
        g_error_free(error);
    } else {
        for (auto *item = items; item; item = item->next) {
            auto *secretItem = SECRET_ITEM(item->data);
            auto *value = loadSecrets ? secret_item_get_secret(secretItem) : nullptr;
            auto *itemAttributes = secret_item_get_attributes(secretItem);
            auto entry = attributesFromItem(itemAttributes);
            if (value) {
                entry.insert(QStringLiteral("secret"), QString::fromUtf8(secret_value_get(value, nullptr)));
                secret_value_unref(value);
            }
            if (itemAttributes)
                g_hash_table_unref(itemAttributes);
            result.append(entry);
        }
    }

    g_list_free_full(items, g_object_unref);
    g_object_unref(service);
    return result;
}

QVariantMap MauiSecretStore::find(const QString &application,
                                  const QString &kind,
                                  const QVariantMap &attributes) const
{
    const auto entries = findAll(application, kind, attributes);
    if (entries.isEmpty())
        return {{QStringLiteral("found"), false}};

    auto result = entries.first().toMap();
    result.insert(QStringLiteral("found"), true);
    return result;
}

bool MauiSecretStore::removeImpl(const QString &application,
                             const QString &kind,
                             const QVariantMap &attributes, GCancellable *cancellation)
{
    QVariantMap storedAttributes = attributes;
    storedAttributes.insert(QStringLiteral("application"), application);
    storedAttributes.insert(QStringLiteral("kind"), kind);
    if (!validAttributes(storedAttributes, true))
        return false;

    GError *error = nullptr;
    auto *service = secret_service_get_sync(SECRET_SERVICE_NONE, cancellation, &error);
    if (!service) {
        if (error)
            g_error_free(error);
        return false;
    }

    auto *attributesTable = attributeTable(storedAttributes);
    const bool result = secret_service_clear_sync(service, sharedSchema(), attributesTable, cancellation, &error);
    g_hash_table_unref(attributesTable);
    g_object_unref(service);

    if (error) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            qWarning() << "MauiSecretStore::remove:" << error->message;
        g_error_free(error);
        return false;
    }

    return result;
}

QVariantList MauiSecretStore::findLegacy(const QString &schemaName,
                                         const QStringList &attributeNames) const
{
    if (schemaName.isEmpty() || attributeNames.isEmpty() || attributeNames.size() > 31)
        return {};

    QVector<QByteArray> names;
    auto schema = legacySchema(schemaName, attributeNames, &names);
    GError *error = nullptr;
    auto *attributesTable = attributeTable(QVariantMap{});
    auto *items = secret_service_search_sync(nullptr,
                                             &schema,
                                             attributesTable,
                                             static_cast<SecretSearchFlags>(SECRET_SEARCH_ALL | SECRET_SEARCH_UNLOCK | SECRET_SEARCH_LOAD_SECRETS),
                                             nullptr,
                                             &error);
    g_hash_table_unref(attributesTable);

    QVariantList result;
    if (error) {
        qWarning() << "MauiSecretStore::findLegacy:" << error->message;
        g_error_free(error);
        return result;
    }

    for (auto *item = items; item; item = item->next) {
        auto *secretItem = SECRET_ITEM(item->data);
        auto *value = secret_item_get_secret(secretItem);
        auto *itemAttributes = secret_item_get_attributes(secretItem);
        auto entry = attributesFromItem(itemAttributes);
        if (value) {
            entry.insert(QStringLiteral("secret"), QString::fromUtf8(secret_value_get(value, nullptr)));
            secret_value_unref(value);
        }
        if (itemAttributes)
            g_hash_table_unref(itemAttributes);
        result.append(entry);
    }

    g_list_free_full(items, g_object_unref);
    return result;
}

bool MauiSecretStore::removeLegacy(const QString &schemaName,
                                   const QStringList &attributeNames,
                                   const QVariantMap &attributes) const
{
    QVector<QByteArray> names;
    auto schema = legacySchema(schemaName, attributeNames, &names);
    auto *attributesTable = attributeTable(attributes);
    GError *error = nullptr;
    const bool result = secret_service_clear_sync(nullptr, &schema, attributesTable, nullptr, &error);
    g_hash_table_unref(attributesTable);

    if (error) {
        qWarning() << "MauiSecretStore::removeLegacy:" << error->message;
        g_error_free(error);
        return false;
    }

    return result;
}

bool MauiSecretStore::migrateLegacy(const QString &legacySchema,
                                    const QStringList &legacyAttributes,
                                    const QString &application,
                                    const QString &kind)
{
    bool success = true;
    for (const auto &entryValue : findLegacy(legacySchema, legacyAttributes)) {
        const auto entry = entryValue.toMap();
        const auto secret = entry.value(QStringLiteral("secret")).toString();
        QVariantMap attributes;
        for (const auto &attributeName : legacyAttributes)
            if (entry.contains(attributeName))
                attributes.insert(attributeName, entry.value(attributeName));
        if (!save(application, kind, attributes, secret)) {
            success = false;
            continue;
        }

        if (!removeLegacy(legacySchema, legacyAttributes, attributes))
            success = false;
    }

    return success;
}

bool MauiSecretStore::save(const QString &application, const QString &kind, const QVariantMap &attributes, const QString &secret, const QString &label)
{
    const bool saved = saveImpl(application, kind, attributes, secret, label);
    if (saved)
        Q_EMIT credentialsChanged(application, kind, attributes);
    return saved;
}

bool MauiSecretStore::remove(const QString &application, const QString &kind, const QVariantMap &attributes)
{
    const bool removed = removeImpl(application, kind, attributes);
    if (removed)
        Q_EMIT credentialsChanged(application, kind, attributes);
    return removed;
}

QVariantList MauiSecretStore::findAll(const QString &application, const QString &kind, const QVariantMap &attributes) const
{
    return findAllImpl(application, kind, attributes, true);
}

quint64 MauiSecretStore::enqueue(std::function<QVariant(GCancellable *)> operation, std::function<void(const QVariant &)> completion)
{
    // Zero reports a full queue; never silently discard credential writes.
    if (m_shuttingDown || m_requests.size() >= 512)
        return 0;
    const auto id = ++m_nextRequest;
    m_requests.enqueue(Request{id, std::move(operation), std::move(completion)});
    startNextRequest();
    return id;
}

void MauiSecretStore::startNextRequest()
{
    if (m_shuttingDown || m_requestRunning || m_requests.isEmpty())
        return;
    m_requestRunning = true;
    auto request = m_requests.dequeue();
    const auto cancellation = makeCancellation();
    m_activeCancellation = cancellation;
    auto *watcher = new QFutureWatcher<QVariant>(this);
    connect(watcher, &QFutureWatcher<QVariant>::finished, this, [this, watcher, id = request.id, completion = std::move(request.completion)]() {
        const auto result = watcher->result();
        watcher->deleteLater();
        m_activeCancellation.reset();
        m_requestRunning = false;
        if (completion)
            completion(result);
        Q_EMIT requestFinished(id, result);
        startNextRequest();
    });
    watcher->setFuture(QtConcurrent::run([operation = std::move(request.operation), cancellation]() {
        return operation(cancellation.get());
    }));
}

quint64 MauiSecretStore::findAsync(const QString &application, const QString &kind, const QVariantMap &attributes)
{
    return enqueue([application, kind, attributes](GCancellable *cancellation) -> QVariant {
        const auto entries = findAllImpl(application, kind, attributes, true, cancellation);
        auto result = entries.isEmpty() ? QVariantMap{} : entries.first().toMap();
        result.insert(QStringLiteral("found"), !entries.isEmpty());
        return result;
    });
}

quint64 MauiSecretStore::findAllAsync(const QString &application, const QString &kind, const QVariantMap &attributes)
{
    return enqueue([application, kind, attributes](GCancellable *cancellation) -> QVariant { return findAllImpl(application, kind, attributes, true, cancellation); });
}

quint64 MauiSecretStore::findMetadataAsync(const QString &application, const QString &kind, const QVariantMap &attributes)
{
    return enqueue([application, kind, attributes](GCancellable *cancellation) -> QVariant { return findAllImpl(application, kind, attributes, false, cancellation); });
}

quint64 MauiSecretStore::saveAsync(const QString &application, const QString &kind, const QVariantMap &attributes, const QString &secret, const QString &label)
{
    return enqueue([application, kind, attributes, secret, label](GCancellable *cancellation) -> QVariant { return saveImpl(application, kind, attributes, secret, label, cancellation); },
        [this, application, kind, attributes](const QVariant &result) {
            if (result.toBool())
                Q_EMIT credentialsChanged(application, kind, attributes);
        });
}

quint64 MauiSecretStore::removeAsync(const QString &application, const QString &kind, const QVariantMap &attributes)
{
    return enqueue([application, kind, attributes](GCancellable *cancellation) -> QVariant { return removeImpl(application, kind, attributes, cancellation); },
        [this, application, kind, attributes](const QVariant &result) {
            if (result.toBool())
                Q_EMIT credentialsChanged(application, kind, attributes);
        });
}
