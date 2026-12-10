using System.Runtime.InteropServices;

namespace Remoteflash.Master;

internal static class Program
{
    private static async Task<int> Main(string[] args)
    {
        Config config;
        try
        {
            config = Config.Parse(args);
        }
        catch (HelpRequested)
        {
            Console.WriteLine(Usage.Text);
            return 0;
        }
        catch (ConfigException error)
        {
            Console.Error.WriteLine("remoteflash_master: " + error.Message);
            Console.Error.WriteLine();
            Console.Error.WriteLine(Usage.Text);
            return 2;
        }

        try
        {
            Log.Configure(config.LogLevel, config.LogFormat);
        }
        catch (ConfigException error)
        {
            Console.Error.WriteLine("remoteflash_master: " + error.Message);
            return 2;
        }

        Store? store = null;
        try
        {
            if (config.ImportSqlite.Length > 0)
            {
                var seed = Path.Combine(config.AccountDir, AccountService.KeyFilename);
                if (!File.Exists(seed) || new FileInfo(seed).Length != 32)
                {
                    throw new InvalidOperationException("--import-sqlite requires the existing 32-byte account signing key");
                }
            }
            store = config.Enterprise
                ? Store.OpenPostgres(config.Postgres, config.DeploymentId)
                : Store.Open(config.DatabasePath);

            if (config.ImportSqlite.Length > 0)
            {
                store!.ImportLegacySqlite(config.ImportSqlite);
                Console.WriteLine("Imported legacy SQLite data into PostgreSQL");
                return 0;
            }

            var organizations = config.Enterprise ? new EnterpriseDirectory(store!) : null;
            organizations?.BindIdentityProvider(config.OidcIssuer, config.OidcClient);
            AccountService? account = null;
            if (config.AccountDir.Length > 0)
            {
                account = new AccountService(config.AccountDir, config.TicketTtl, store!);
                if (config.AccountPublicKey.Length > 0 &&
                    !config.AccountPublicKey.AsSpan().SequenceEqual(account.PublicKey))
                {
                    throw new InvalidOperationException(
                        "--account-pubkey does not match the signing key in --account-dir");
                }
                config.AccountPublicKey = account.PublicKey;
                Console.WriteLine(
                    $"account control plane enabled (public key {Convert.ToBase64String(account.PublicKey)})");
            }

            var master = new Master(config)
            {
                Store = store, Account = account,
                Organizations = organizations,
            };
            master.Audit.UseStore(store);
            master.LoadBindings();
            master.LoadForwarderDrains();

            if (config.ForgetId.Length > 0)
            {
                if (!Protocol.ValidId(config.ForgetId))
                {
                    throw new InvalidOperationException($"invalid device id \"{config.ForgetId}\"");
                }
                // The relay binding and the account device are separate
                // registries; forget-id clears both so a deleted device cannot
                // keep a plan slot or resolve through a stale binding.
                bool forgotBinding = master.ForgetId(config.ForgetId);
                bool forgotDevice = account?.TryDeleteDevice(config.ForgetId) ?? false;
                if (!forgotBinding && !forgotDevice)
                {
                    throw new InvalidOperationException($"id {config.ForgetId} is not bound");
                }
                Console.WriteLine($"forgot device id {config.ForgetId}");
                return 0;
            }

            if (config.AccountPublicKey.Length > 0 && account is null)
            {
                Console.WriteLine("account authentication enabled (ed25519 tickets required)");
            }
            else if (config.AccessKey.Length > 0)
            {
                Console.WriteLine("deployment access key enabled");
            }
            if (config.TokenSecret.Length > 0)
            {
                Console.WriteLine("relay tokens are HMAC-protected");
            }

            using var shutdown = new CancellationTokenSource();
            using var oidc = config.OidcIssuer.Length == 0 ? null : new OidcLogin(config);
            var password = config.Enterprise && config.OidcIssuer.Length == 0 ? new PasswordSignIn() : null;
            var admin = new AdminServer(master, oidc: oidc, password: password);
            var customer = new AdminServer(master, publicListener: true, oidc: oidc, password: password);
            try
            {
                await admin.StartAsync(shutdown.Token).ConfigureAwait(false);
                await customer.StartAsync(shutdown.Token).ConfigureAwait(false);
                await master.StartAsync(shutdown.Token).ConfigureAwait(false);
                if (config.AdminAddr.Length > 0)
                {
                    Console.WriteLine($"admin console: http://{config.AdminAddr}/");
                }
                await WaitForShutdownAsync(shutdown).ConfigureAwait(false);
                Log.Info("shutting down");
            }
            finally
            {
                await customer.StopAsync().ConfigureAwait(false);
                await admin.StopAsync().ConfigureAwait(false);
                await master.StopAsync().ConfigureAwait(false);
            }
            return 0;
        }
        catch (Exception error)
        {
            Log.Error("fatal", ("error", error.Message));
            return 1;
        }
        finally
        {
            store?.Dispose();
        }
    }

    private static async Task WaitForShutdownAsync(CancellationTokenSource shutdown)
    {
        var stop = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        ConsoleCancelEventHandler handler = (_, eventArgs) =>
        {
            eventArgs.Cancel = true;
            shutdown.Cancel();
            stop.TrySetResult();
        };
        Console.CancelKeyPress += handler;
        using PosixSignalRegistration sigint = PosixSignalRegistration.Create(PosixSignal.SIGINT, context =>
        {
            context.Cancel = true;
            shutdown.Cancel();
            stop.TrySetResult();
        });
        using PosixSignalRegistration sigterm = PosixSignalRegistration.Create(PosixSignal.SIGTERM, context =>
        {
            context.Cancel = true;
            shutdown.Cancel();
            stop.TrySetResult();
        });
        try
        {
            await stop.Task.ConfigureAwait(false);
        }
        finally
        {
            Console.CancelKeyPress -= handler;
        }
    }
}
