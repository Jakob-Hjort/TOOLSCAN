
namespace ToolScan.Api.Models;

public class Tool
{
    public int Id { get; set; }

    public string Manufacturer { get; set; } = string.Empty;

    public string Model { get; set; } = string.Empty;

    public string BluetoothAddress { get; set; } = string.Empty;

    public string AddressType { get; set; } = string.Empty;

    public DateTime RegisteredAt { get; set; } = DateTime.UtcNow;

    public int? ToolModelId { get; set; }
    public ToolModel? ToolModel { get; set; }
    public Guid? RegistrationId { get; set; }
}
