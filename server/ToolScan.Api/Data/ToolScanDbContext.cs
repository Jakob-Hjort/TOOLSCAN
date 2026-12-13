using Microsoft.EntityFrameworkCore;
using ToolScan.Api.Models;

namespace ToolScan.Api.Data;

public class ToolScanDbContext : DbContext
{
    public ToolScanDbContext(DbContextOptions<ToolScanDbContext> options)
        : base(options)
    {
    }

    public DbSet<Tool> Tools { get; set; }
    public DbSet<Manufacturer> Manufacturers { get; set; }
    public DbSet<Series> Series { get; set; }
    public DbSet<ToolModel> ToolModels { get; set; }

    protected override void OnModelCreating(ModelBuilder modelBuilder)
{
    modelBuilder.Entity<Tool>()
        .HasIndex(t => t.RegistrationId)
        .IsUnique();
}
}