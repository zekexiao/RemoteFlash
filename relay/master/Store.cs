// SQLite persistence for the master. One database file holds the device id
// bindings, the built-in account control plane and the admin audit trail, so a
// deployment keeps a single volume and a single file to back up. The relay
// data plane never queries the database while forwarding traffic: it only
// reads the in-memory account snapshot and revocation cutoffs.
//
// The account tables are small (a self-hosted relay has hundreds, not
// millions, of rows), so AccountService keeps its in-memory maps as the
// working set and SaveAccount rewrites the tables in one transaction. That
// keeps every mutation all-or-nothing without teaching each account operation
// its own SQL statements.
//
// The schema, PRAGMAs and user_version match the retired Go master so an
// existing deployment can switch binaries against the same file.

using System.Text;
using Microsoft.Data.Sqlite;

namespace Remoteflash.Master;

public sealed class Store : IDisposable
{
    public const int SchemaVersion = 1;

    private static readonly byte[] SqliteHeader = "SQLite format 3\u0000"u8.ToArray();

    private readonly SqliteConnection _connection;
    private readonly object _gate = new();

    public string Path { get; }

    private Store(SqliteConnection connection, string path)
    {
        _connection = connection;
        Path = path;
    }

    /// <summary>An empty path disables persistence and returns null.</summary>
    public static Store? Open(string path)
    {
        if (path.Length == 0)
        {
            return null;
        }
        string? directory = System.IO.Path.GetDirectoryName(System.IO.Path.GetFullPath(path));
        if (directory is { Length: > 0 })
        {
            Directory.CreateDirectory(directory);
        }

        Dictionary<string, byte[]> legacy = TakeLegacyState(path);

        var connection = new SqliteConnection(new SqliteConnectionStringBuilder
        {
            DataSource = path,
            Mode = SqliteOpenMode.ReadWriteCreate,
            Cache = SqliteCacheMode.Default,
            // Dispose must release the file handle: TakeLegacyState and a
            // quick restart both reopen the same path, and a pooled handle
            // would keep it locked.
            Pooling = false,
        }.ToString());
        connection.Open();

        var store = new Store(connection, path);
        try
        {
            foreach (string pragma in new[]
                     {
                         "PRAGMA busy_timeout = 5000",
                         "PRAGMA journal_mode = WAL",
                         "PRAGMA synchronous = NORMAL",
                         "PRAGMA foreign_keys = OFF",
                     })
            {
                using SqliteCommand command = connection.CreateCommand();
                command.CommandText = pragma;
                command.ExecuteNonQuery();
            }
            TryRestrictFile(path, 0x180);
            store.Migrate();
        }
        catch
        {
            connection.Dispose();
            throw;
        }
        foreach (string sidecar in new[] { path + "-wal", path + "-shm" })
        {
            TryRestrictFile(sidecar, 0x180);
        }
        if (legacy.Count > 0)
        {
            try
            {
                store.ImportBindings(legacy);
            }
            catch
            {
                connection.Dispose();
                throw;
            }
            Log.Info("imported device id bindings", ("count", legacy.Count), ("database", path));
        }
        return store;
    }

    public void Dispose()
    {
        lock (_gate)
        {
            _connection.Dispose();
        }
    }

    private static void TryRestrictFile(string path, int mode)
    {
        if (OperatingSystem.IsWindows())
        {
            return;
        }
        try
        {
            File.SetUnixFileMode(path, (UnixFileMode)mode);
        }
        catch (IOException)
        {
        }
        catch (UnauthorizedAccessException)
        {
        }
    }

    private void Migrate()
    {
        int version;
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = "PRAGMA user_version";
            version = Convert.ToInt32(command.ExecuteScalar());
        }
        if (version > SchemaVersion)
        {
            throw new InvalidOperationException(
                $"database {Path} uses schema version {version}, newer than this binary ({SchemaVersion})");
        }
        if (version == SchemaVersion)
        {
            return;
        }
        lock (_gate)
        {
            using SqliteTransaction transaction = _connection.BeginTransaction();
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.Transaction = transaction;
                command.CommandText = Schema;
                command.ExecuteNonQuery();
            }
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.Transaction = transaction;
                command.CommandText = $"PRAGMA user_version = {SchemaVersion}";
                command.ExecuteNonQuery();
            }
            transaction.Commit();
        }
    }

    // ---------------------------------------------------------------- bindings

    public Dictionary<string, byte[]> LoadBindings()
    {
        var output = new Dictionary<string, byte[]>(StringComparer.Ordinal);
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = "SELECT id, host_key FROM host_bindings";
            using SqliteDataReader reader = command.ExecuteReader();
            while (reader.Read())
            {
                string id = reader.GetString(0);
                byte[] key = reader.GetFieldValue<byte[]>(1);
                if (key.Length != Wire.IdentityKeySize || !Protocol.ValidId(id))
                {
                    continue;
                }
                output[id] = key;
            }
        }
        return output;
    }

    public void SaveBinding(string id, ReadOnlySpan<byte> key)
    {
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = "INSERT INTO host_bindings (id, host_key) VALUES ($id, $key) " +
                                  "ON CONFLICT(id) DO UPDATE SET host_key = excluded.host_key";
            command.Parameters.AddWithValue("$id", id);
            command.Parameters.AddWithValue("$key", key.ToArray());
            command.ExecuteNonQuery();
        }
    }

    public void DeleteBinding(string id)
    {
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = "DELETE FROM host_bindings WHERE id = $id";
            command.Parameters.AddWithValue("$id", id);
            command.ExecuteNonQuery();
        }
    }

    private void ImportBindings(Dictionary<string, byte[]> bindings)
    {
        lock (_gate)
        {
            using SqliteTransaction transaction = _connection.BeginTransaction();
            using (SqliteCommand count = _connection.CreateCommand())
            {
                count.Transaction = transaction;
                count.CommandText = "SELECT COUNT(*) FROM host_bindings";
                if (Convert.ToInt32(count.ExecuteScalar()) > 0)
                {
                    return;
                }
            }
            using (SqliteCommand insert = _connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = "INSERT INTO host_bindings (id, host_key) VALUES ($id, $key)";
                SqliteParameter idParameter = insert.Parameters.Add("$id", SqliteType.Text);
                SqliteParameter keyParameter = insert.Parameters.Add("$key", SqliteType.Blob);
                foreach (var (id, key) in bindings)
                {
                    idParameter.Value = id;
                    keyParameter.Value = key;
                    insert.ExecuteNonQuery();
                }
            }
            transaction.Commit();
        }
    }

    // ------------------------------------------------------------ legacy import

    /// <summary>
    /// Imports a pre-SQLite text binding file. It is moved to
    /// &lt;path&gt;.pre-sqlite so SQLite can create the database at the original
    /// path and a failed migration never destroys the old data.
    /// </summary>
    private static Dictionary<string, byte[]> TakeLegacyState(string path)
    {
        byte[] data;
        try
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            using var memory = new MemoryStream();
            stream.CopyTo(memory);
            data = memory.ToArray();
        }
        catch (FileNotFoundException)
        {
            return [];
        }
        catch (DirectoryNotFoundException)
        {
            return [];
        }
        if (data.Length == 0 || data.AsSpan().StartsWith(SqliteHeader))
        {
            return [];
        }
        Dictionary<string, byte[]> bindings = ParseLegacyBindings(data);
        string backup = UniqueBackupName(path, ".pre-sqlite");
        File.Move(path, backup);
        Log.Info("moved legacy state file", ("backup", backup));
        return bindings;
    }

    /// <summary>
    /// Imports bindings from a text state file that is not the database path
    /// itself, for --state-file plus an explicit --db.
    /// </summary>
    public void ImportLegacyStateFile(string path)
    {
        byte[] data;
        try
        {
            data = File.ReadAllBytes(path);
        }
        catch (FileNotFoundException)
        {
            return;
        }
        catch (DirectoryNotFoundException)
        {
            return;
        }
        if (data.Length == 0 || data.AsSpan().StartsWith(SqliteHeader))
        {
            return;
        }
        Dictionary<string, byte[]> bindings = ParseLegacyBindings(data);
        ImportBindings(bindings);
        string backup = UniqueBackupName(path, ".pre-sqlite");
        File.Move(path, backup);
        Log.Info("imported device id bindings", ("count", bindings.Count), ("source", path), ("backup", backup));
    }

    private static string UniqueBackupName(string path, string suffix)
    {
        string candidate = path + suffix;
        for (int i = 1; i < 100; i++)
        {
            if (!File.Exists(candidate))
            {
                return candidate;
            }
            candidate = $"{path}.{i}{suffix}";
        }
        return candidate;
    }

    private static Dictionary<string, byte[]> ParseLegacyBindings(byte[] data)
    {
        var bindings = new Dictionary<string, byte[]>(StringComparer.Ordinal);
        foreach (string line in Encoding.UTF8.GetString(data).Split('\n'))
        {
            string[] fields = line.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (fields.Length != 2 || !Protocol.ValidId(fields[0]))
            {
                continue;
            }
            byte[] key;
            try
            {
                key = Convert.FromHexString(fields[1]);
            }
            catch (FormatException)
            {
                continue;
            }
            if (key.Length != Wire.IdentityKeySize)
            {
                continue;
            }
            bindings[fields[0]] = key;
        }
        return bindings;
    }

    // ---------------------------------------------------------------- accounts

    /// <summary>
    /// Loads the stored account tables. Found is false when the database has
    /// never held account data, which triggers the one-time account.json import.
    /// </summary>
    public (AccountData Data, bool Found) LoadAccount()
    {
        AccountData data = AccountData.Create();
        bool found = false;
        lock (_gate)
        {
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.CommandText = """
                    SELECT id, email, password_salt, password_hash, password_iterations,
                           tenant_id, plan, created_at, status FROM account_users
                    """;
                using SqliteDataReader reader = command.ExecuteReader();
                while (reader.Read())
                {
                    var user = new AccountUser
                    {
                        Id = reader.GetString(0),
                        Email = reader.GetString(1),
                        PasswordSalt = reader.GetFieldValue<byte[]>(2),
                        PasswordHash = reader.GetFieldValue<byte[]>(3),
                        PasswordIterations = reader.GetInt32(4),
                        TenantId = reader.GetFieldValue<byte[]>(5),
                        Plan = reader.GetString(6),
                        CreatedAt = reader.GetInt64(7),
                        Status = reader.GetString(8),
                    };
                    data.Users[user.Id] = user;
                    found = true;
                }
            }
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.CommandText = "SELECT token_hash, user_id, created_at, expires_at FROM account_sessions";
                using SqliteDataReader reader = command.ExecuteReader();
                while (reader.Read())
                {
                    data.Sessions[reader.GetString(0)] = new AccountSession
                    {
                        UserId = reader.GetString(1),
                        CreatedAt = reader.GetInt64(2),
                        ExpiresAt = reader.GetInt64(3),
                    };
                    found = true;
                }
            }
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.CommandText = """
                    SELECT device_id, host_key, user_id, name, refresh_hash, created_at, last_seen
                    FROM account_devices
                    """;
                using SqliteDataReader reader = command.ExecuteReader();
                while (reader.Read())
                {
                    var device = new AccountDevice
                    {
                        DeviceId = reader.GetString(0),
                        HostKey = reader.GetFieldValue<byte[]>(1),
                        UserId = reader.GetString(2),
                        Name = reader.GetString(3),
                        RefreshHash = reader.GetString(4),
                        CreatedAt = reader.GetInt64(5),
                        LastSeen = reader.GetInt64(6),
                    };
                    data.Devices[device.DeviceId] = device;
                    found = true;
                }
            }
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.CommandText = """
                    SELECT code_hash, user_id, name, created_at, expires_at, used
                    FROM account_enrollments
                    """;
                using SqliteDataReader reader = command.ExecuteReader();
                while (reader.Read())
                {
                    data.Enrollments[reader.GetString(0)] = new AccountEnrollment
                    {
                        UserId = reader.GetString(1),
                        Name = reader.GetString(2),
                        CreatedAt = reader.GetInt64(3),
                        ExpiresAt = reader.GetInt64(4),
                        Used = reader.GetInt64(5) != 0,
                    };
                    found = true;
                }
            }
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.CommandText = "SELECT device_id, user_id, permission FROM account_shares";
                using SqliteDataReader reader = command.ExecuteReader();
                while (reader.Read())
                {
                    data.Shares[AccountService.ShareKey(reader.GetString(0), reader.GetString(1))] = reader.GetString(2);
                    found = true;
                }
            }
            using (SqliteCommand command = _connection.CreateCommand())
            {
                command.CommandText = "SELECT kind, key, cutoff FROM account_revocations";
                using SqliteDataReader reader = command.ExecuteReader();
                while (reader.Read())
                {
                    string kind = reader.GetString(0);
                    string key = reader.GetString(1);
                    long cutoff = reader.GetInt64(2);
                    switch (kind)
                    {
                        case "device":
                            data.RevokedDevices[key] = cutoff;
                            break;
                        case "tenant":
                            data.RevokedTenants[key] = cutoff;
                            break;
                        case "user":
                            data.RevokedUsers[key] = cutoff;
                            break;
                    }
                    found = true;
                }
            }
        }
        return (data, found);
    }

    public void SaveAccount(AccountData data)
    {
        lock (_gate)
        {
            using SqliteTransaction transaction = _connection.BeginTransaction();
            foreach (string table in new[]
                     {
                         "account_users", "account_sessions", "account_devices",
                         "account_enrollments", "account_shares", "account_revocations",
                     })
            {
                using SqliteCommand delete = _connection.CreateCommand();
                delete.Transaction = transaction;
                delete.CommandText = "DELETE FROM " + table;
                delete.ExecuteNonQuery();
            }

            using (SqliteCommand insert = _connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = """
                    INSERT INTO account_users
                      (id, email, password_salt, password_hash, password_iterations,
                       tenant_id, plan, created_at, status)
                    VALUES ($id, $email, $salt, $hash, $iterations, $tenant, $plan, $created, $status)
                    """;
                SqliteParameter id = insert.Parameters.Add("$id", SqliteType.Text);
                SqliteParameter email = insert.Parameters.Add("$email", SqliteType.Text);
                SqliteParameter salt = insert.Parameters.Add("$salt", SqliteType.Blob);
                SqliteParameter hash = insert.Parameters.Add("$hash", SqliteType.Blob);
                SqliteParameter iterations = insert.Parameters.Add("$iterations", SqliteType.Integer);
                SqliteParameter tenant = insert.Parameters.Add("$tenant", SqliteType.Blob);
                SqliteParameter plan = insert.Parameters.Add("$plan", SqliteType.Text);
                SqliteParameter created = insert.Parameters.Add("$created", SqliteType.Integer);
                SqliteParameter status = insert.Parameters.Add("$status", SqliteType.Text);
                foreach (AccountUser user in data.Users.Values)
                {
                    id.Value = user.Id;
                    email.Value = user.Email;
                    salt.Value = user.PasswordSalt;
                    hash.Value = user.PasswordHash;
                    iterations.Value = user.PasswordIterations;
                    tenant.Value = user.TenantId;
                    plan.Value = user.Plan;
                    created.Value = user.CreatedAt;
                    status.Value = user.Status;
                    insert.ExecuteNonQuery();
                }
            }

            using (SqliteCommand insert = _connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = """
                    INSERT INTO account_sessions (token_hash, user_id, created_at, expires_at)
                    VALUES ($hash, $user, $created, $expires)
                    """;
                SqliteParameter tokenHash = insert.Parameters.Add("$hash", SqliteType.Text);
                SqliteParameter userId = insert.Parameters.Add("$user", SqliteType.Text);
                SqliteParameter createdAt = insert.Parameters.Add("$created", SqliteType.Integer);
                SqliteParameter expiresAt = insert.Parameters.Add("$expires", SqliteType.Integer);
                foreach (var (hash, session) in data.Sessions)
                {
                    tokenHash.Value = hash;
                    userId.Value = session.UserId;
                    createdAt.Value = session.CreatedAt;
                    expiresAt.Value = session.ExpiresAt;
                    insert.ExecuteNonQuery();
                }
            }

            using (SqliteCommand insert = _connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = """
                    INSERT INTO account_devices
                      (device_id, host_key, user_id, name, refresh_hash, created_at, last_seen)
                    VALUES ($device, $key, $user, $name, $refresh, $created, $seen)
                    """;
                SqliteParameter deviceId = insert.Parameters.Add("$device", SqliteType.Text);
                SqliteParameter hostKey = insert.Parameters.Add("$key", SqliteType.Blob);
                SqliteParameter userId = insert.Parameters.Add("$user", SqliteType.Text);
                SqliteParameter name = insert.Parameters.Add("$name", SqliteType.Text);
                SqliteParameter refresh = insert.Parameters.Add("$refresh", SqliteType.Text);
                SqliteParameter createdAt = insert.Parameters.Add("$created", SqliteType.Integer);
                SqliteParameter lastSeen = insert.Parameters.Add("$seen", SqliteType.Integer);
                foreach (AccountDevice device in data.Devices.Values)
                {
                    deviceId.Value = device.DeviceId;
                    hostKey.Value = device.HostKey;
                    userId.Value = device.UserId;
                    name.Value = device.Name;
                    refresh.Value = device.RefreshHash;
                    createdAt.Value = device.CreatedAt;
                    lastSeen.Value = device.LastSeen;
                    insert.ExecuteNonQuery();
                }
            }

            using (SqliteCommand insert = _connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = """
                    INSERT INTO account_enrollments
                      (code_hash, user_id, name, created_at, expires_at, used)
                    VALUES ($hash, $user, $name, $created, $expires, $used)
                    """;
                SqliteParameter codeHash = insert.Parameters.Add("$hash", SqliteType.Text);
                SqliteParameter userId = insert.Parameters.Add("$user", SqliteType.Text);
                SqliteParameter name = insert.Parameters.Add("$name", SqliteType.Text);
                SqliteParameter createdAt = insert.Parameters.Add("$created", SqliteType.Integer);
                SqliteParameter expiresAt = insert.Parameters.Add("$expires", SqliteType.Integer);
                SqliteParameter used = insert.Parameters.Add("$used", SqliteType.Integer);
                foreach (var (hash, enrollment) in data.Enrollments)
                {
                    codeHash.Value = hash;
                    userId.Value = enrollment.UserId;
                    name.Value = enrollment.Name;
                    createdAt.Value = enrollment.CreatedAt;
                    expiresAt.Value = enrollment.ExpiresAt;
                    used.Value = enrollment.Used ? 1 : 0;
                    insert.ExecuteNonQuery();
                }
            }

            using (SqliteCommand insert = _connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = """
                    INSERT INTO account_shares (device_id, user_id, permission)
                    VALUES ($device, $user, $permission)
                    """;
                SqliteParameter deviceId = insert.Parameters.Add("$device", SqliteType.Text);
                SqliteParameter userId = insert.Parameters.Add("$user", SqliteType.Text);
                SqliteParameter permission = insert.Parameters.Add("$permission", SqliteType.Text);
                foreach (var (key, value) in data.Shares)
                {
                    int slash = key.IndexOf('/');
                    if (slash < 0)
                    {
                        continue;
                    }
                    deviceId.Value = key[..slash];
                    userId.Value = key[(slash + 1)..];
                    permission.Value = value;
                    insert.ExecuteNonQuery();
                }
            }

            using (SqliteCommand insert = _connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = """
                    INSERT INTO account_revocations (kind, key, cutoff)
                    VALUES ($kind, $key, $cutoff)
                    """;
                SqliteParameter kind = insert.Parameters.Add("$kind", SqliteType.Text);
                SqliteParameter key = insert.Parameters.Add("$key", SqliteType.Text);
                SqliteParameter cutoff = insert.Parameters.Add("$cutoff", SqliteType.Integer);
                void Add(string group, IEnumerable<KeyValuePair<string, long>> values)
                {
                    foreach (var (valueKey, valueCutoff) in values)
                    {
                        kind.Value = group;
                        key.Value = valueKey;
                        cutoff.Value = valueCutoff;
                        insert.ExecuteNonQuery();
                    }
                }
                Add("device", data.RevokedDevices);
                Add("tenant", data.RevokedTenants);
                Add("user", data.RevokedUsers);
            }

            transaction.Commit();
        }
    }

    // ------------------------------------------------------------------- audit

    public void AddAudit(AuditEvent entry)
    {
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = """
                INSERT INTO audit_events (time, kind, actor, detail, remote)
                VALUES ($time, $kind, $actor, $detail, $remote)
                """;
            command.Parameters.AddWithValue("$time", entry.Time);
            command.Parameters.AddWithValue("$kind", entry.Kind);
            command.Parameters.AddWithValue("$actor", entry.Actor);
            command.Parameters.AddWithValue("$detail", entry.Detail);
            command.Parameters.AddWithValue("$remote", entry.Remote);
            command.ExecuteNonQuery();
        }
    }

    public int AuditCount()
    {
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = "SELECT COUNT(*) FROM audit_events";
            return Convert.ToInt32(command.ExecuteScalar());
        }
    }

    /// <summary>Keeps the newest <paramref name="keep"/> events.</summary>
    public void PruneAudit(int keep)
    {
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = """
                DELETE FROM audit_events WHERE id <= (
                  SELECT id FROM audit_events ORDER BY id DESC LIMIT 1 OFFSET $keep)
                """;
            command.Parameters.AddWithValue("$keep", keep);
            command.ExecuteNonQuery();
        }
    }

    public List<AuditEvent> RecentAudit(int limit)
    {
        if (limit <= 0 || limit > AuditLog.MaxEvents)
        {
            limit = AuditLog.MaxEvents;
        }
        var output = new List<AuditEvent>(limit);
        lock (_gate)
        {
            using SqliteCommand command = _connection.CreateCommand();
            command.CommandText = """
                SELECT time, kind, actor, detail, remote
                FROM audit_events ORDER BY id DESC LIMIT $limit
                """;
            command.Parameters.AddWithValue("$limit", limit);
            using SqliteDataReader reader = command.ExecuteReader();
            while (reader.Read())
            {
                output.Add(new AuditEvent
                {
                    Time = reader.GetInt64(0),
                    Kind = reader.GetString(1),
                    Actor = reader.GetString(2),
                    Detail = reader.GetString(3),
                    Remote = reader.GetString(4),
                });
            }
        }
        return output;
    }

    private const string Schema = """
        CREATE TABLE IF NOT EXISTS host_bindings (
            id       TEXT PRIMARY KEY,
            host_key BLOB NOT NULL
        );

        CREATE TABLE IF NOT EXISTS account_users (
            id                  TEXT PRIMARY KEY,
            email               TEXT NOT NULL UNIQUE,
            password_salt       BLOB NOT NULL,
            password_hash       BLOB NOT NULL,
            password_iterations INTEGER NOT NULL,
            tenant_id           BLOB NOT NULL,
            plan                TEXT NOT NULL,
            created_at          INTEGER NOT NULL,
            status              TEXT NOT NULL
        );

        CREATE TABLE IF NOT EXISTS account_sessions (
            token_hash TEXT PRIMARY KEY,
            user_id    TEXT NOT NULL,
            created_at INTEGER NOT NULL,
            expires_at INTEGER NOT NULL
        );
        CREATE INDEX IF NOT EXISTS account_sessions_user ON account_sessions(user_id);

        CREATE TABLE IF NOT EXISTS account_devices (
            device_id    TEXT PRIMARY KEY,
            host_key     BLOB NOT NULL,
            user_id      TEXT NOT NULL,
            name         TEXT NOT NULL,
            refresh_hash TEXT NOT NULL,
            created_at   INTEGER NOT NULL,
            last_seen    INTEGER NOT NULL
        );
        CREATE INDEX IF NOT EXISTS account_devices_user ON account_devices(user_id);

        CREATE TABLE IF NOT EXISTS account_enrollments (
            code_hash  TEXT PRIMARY KEY,
            user_id    TEXT NOT NULL,
            name       TEXT NOT NULL,
            created_at INTEGER NOT NULL,
            expires_at INTEGER NOT NULL,
            used       INTEGER NOT NULL
        );

        CREATE TABLE IF NOT EXISTS account_shares (
            device_id  TEXT NOT NULL,
            user_id    TEXT NOT NULL,
            permission TEXT NOT NULL,
            PRIMARY KEY (device_id, user_id)
        );

        CREATE TABLE IF NOT EXISTS account_revocations (
            kind   TEXT NOT NULL,
            key    TEXT NOT NULL,
            cutoff INTEGER NOT NULL,
            PRIMARY KEY (kind, key)
        );

        CREATE TABLE IF NOT EXISTS audit_events (
            id     INTEGER PRIMARY KEY AUTOINCREMENT,
            time   INTEGER NOT NULL,
            kind   TEXT NOT NULL,
            actor  TEXT NOT NULL,
            detail TEXT NOT NULL,
            remote TEXT NOT NULL
        );
        """;
}
