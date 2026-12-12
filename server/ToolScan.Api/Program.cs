using Microsoft.EntityFrameworkCore;
using ToolScan.Api.Data;
using ToolScan.Api.Models;

var builder = WebApplication.CreateBuilder(args);
builder.Services.AddDbContext<ToolScanDbContext>(options =>
    options.UseSqlite("Data Source=toolscan.db"));

var app = builder.Build();

app.MapGet("/", () => "Hello World!");

app.MapGet("/api/health", () =>
{
    return Results.Ok(new
    {
        status = "online",
        service = "TOOLSCAN API"
    });
});

app.MapPost("/api/tools", async (Tool tool, ToolScanDbContext db) =>
{
    db.Tools.Add(tool);
    await db.SaveChangesAsync();

    return Results.Created($"/api/tools/{tool.Id}", tool);
});


app.Run();

