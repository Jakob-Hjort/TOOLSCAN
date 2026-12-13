namespace ToolScan.Api.Models;

public class ToolModel
{
    public int Id { get; set; }
    public string Name { get; set; } = string.Empty;

    public int SeriesId { get; set; }
    public Series Series { get; set; } = null!;
}