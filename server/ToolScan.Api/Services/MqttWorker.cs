using MQTTnet;
using System.Text.Json;
using ToolScan.Api.Models;


namespace ToolScan.Api.Services;

public class MqttWorker : BackgroundService
{
    private readonly ILogger<MqttWorker> _logger;
    private readonly IServiceScopeFactory _scopeFactory;

    public MqttWorker(
    ILogger<MqttWorker> logger,
    IServiceScopeFactory scopeFactory)
    {
        _logger = logger;
        _scopeFactory = scopeFactory;
    }


    protected override async Task ExecuteAsync(CancellationToken stoppingToken)
    {
        var factory = new MqttClientFactory();
        using var client = factory.CreateMqttClient();

        client.ApplicationMessageReceivedAsync += async e =>
    {
        var json = e.ApplicationMessage.ConvertPayloadToString();

        try
        {
            var request = JsonSerializer.Deserialize<CreateToolRequest>(
                json,
                new JsonSerializerOptions(JsonSerializerDefaults.Web));

            if (request == null || request.RegistrationId == Guid.Empty)
            {
                _logger.LogWarning("Ugyldig MQTT-registrering.");
                return;
            }

            _logger.LogInformation(
                "MQTT registrering: Model={ModelId}, BLE={Address}, ID={RegistrationId}",
                request.ToolModelId,
                request.BluetoothAddress,
                request.RegistrationId);

            // Opret et scope til databasearbejdet
            using var scope = _scopeFactory.CreateScope();

            // Hent vores fælles registreringsservice
            var registrationService = scope.ServiceProvider
                .GetRequiredService<ToolRegistrationService>();

            // Gem registreringen i SQLite
            var (tool, status) = await registrationService.RegisterAsync(request);

            // Vis resultatet i terminalen
            _logger.LogInformation(
                "MQTT registrering gemt: Status={Status}, ToolId={ToolId}",
                status,
                tool?.Id);

            if (status is "created" or "already_registered")
            {
                var ackJson = JsonSerializer.Serialize(new
                {
                    registrationId = request.RegistrationId,
                    status,
                    toolId = tool!.Id
                });

                var message = new MqttApplicationMessageBuilder()
                    .WithTopic("toolscan/registrations/ack")
                    .WithPayload(ackJson)
                    .WithQualityOfServiceLevel(
                        MQTTnet.Protocol.MqttQualityOfServiceLevel.AtLeastOnce)
                    .Build();

                await client.PublishAsync(message, stoppingToken);
            }
        }
        catch (JsonException)
        {
            _logger.LogWarning("MQTT-beskeden indeholder ugyldig JSON.");
        }
        catch (Exception ex)
        {
            _logger.LogError(ex, "Fejl under MQTT-registrering.");
        }
    };

        var options = new MqttClientOptionsBuilder()
            .WithTcpServer("10.0.0.215", 1883)
            .WithCredentials(
                "toolscan",
                Environment.GetEnvironmentVariable("TOOLSCAN_MQTT_PASSWORD")
                    ?? throw new InvalidOperationException("MQTT-adgangskode mangler."))
            .WithClientId("toolscan-api-dev")
            .Build();

        while (!stoppingToken.IsCancellationRequested)
        {
            try
            {
                if (!client.IsConnected)
                {
                    _logger.LogInformation("Forsøger at forbinde til MQTT...");

                    var result = await client.ConnectAsync(options, stoppingToken);

                    if (client.IsConnected)
                    {
                        await client.SubscribeAsync("toolscan/registrations");

                        _logger.LogInformation(
                            "TOOLSCAN MQTT-modtager er forbundet.");
                    }
                    else
                    {
                        _logger.LogWarning(
                            "MQTT-forbindelse afvist: {ResultCode}",
                            result.ResultCode);
                    }
                }
            }
            catch (OperationCanceledException) when (stoppingToken.IsCancellationRequested)
            {
                break;
            }
            catch (Exception ex)
            {
                _logger.LogWarning(ex, "MQTT-forbindelsen fejlede.");
            }

            try
            {
                await Task.Delay(TimeSpan.FromSeconds(5), stoppingToken);
            }
            catch (OperationCanceledException)
            {
                break;
            }
        }
    }
}