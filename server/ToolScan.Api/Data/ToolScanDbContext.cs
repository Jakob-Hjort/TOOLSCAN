
using Microsoft.EntityFrameworkCore;
using ToolScan.Api.Models;

namespace ToolScan.Api.Data;

public class ToolScanDbContext : DbContext
{
    public ToolScanDbContext(
        DbContextOptions<ToolScanDbContext> options)
        : base(options)
    {
    }

    public DbSet<Tool> Tools { get; set; }
}
