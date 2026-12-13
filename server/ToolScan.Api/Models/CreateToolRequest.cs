namespace ToolScan.Api.Models;

public class CreateToolRequest
{
    public int ToolModelId { get; set; }
    public string BluetoothAddress { get; set; } = string.Empty;
    public string AddressType { get; set; } = string.Empty;
    public Guid RegistrationId { get; set; }
}