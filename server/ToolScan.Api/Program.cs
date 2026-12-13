using Microsoft.EntityFrameworkCore;
using ToolScan.Api.Data;
using ToolScan.Api.Models;
using ToolScan.Api.Services;

var builder = WebApplication.CreateBuilder(args);
builder.Services.AddDbContext<ToolScanDbContext>(options =>
    options.UseSqlite("Data Source=toolscan.db"));

builder.Services.AddHostedService<MqttWorker>();
builder.Services.AddScoped<ToolRegistrationService>();

var app = builder.Build();

using (var scope = app.Services.CreateScope())
{
    var db = scope.ServiceProvider.GetRequiredService<ToolScanDbContext>();
    db.Database.Migrate();
}

app.MapGet("/", () => "Hello World!");

app.MapGet("/api/health", () =>
{
    return Results.Ok(new
    {
        status = "online",
        service = "TOOLSCAN API"
    });
});

app.MapPost("/api/tools", async (
    CreateToolRequest request,
    ToolRegistrationService registrationService) =>
{
    var (tool, status) = await registrationService.RegisterAsync(request);

    return status switch
    {
        "created" => Results.Created($"/api/tools/{tool!.Id}", tool),

        "already_registered" => Results.Ok(new
        {
            tool!.Id,
            tool.RegistrationId,
            status
        }),

        "model_not_found" => Results.BadRequest("Den valgte model findes ikke."),

        _ => Results.BadRequest("Ugyldige registreringsdata.")
    };
});

app.MapGet("/api/manufacturers", async (ToolScanDbContext db) =>
{
    var manufacturers = await db.Manufacturers
        .AsNoTracking()
        .OrderBy(m => m.Name)
        .Select(m => new { m.Id, m.Name })
        .ToListAsync();

    return Results.Ok(manufacturers);
});

app.MapGet("/api/manufacturers/{id:int}/series",
    async (int id, ToolScanDbContext db) =>
{
    var series = await db.Series
        .AsNoTracking()
        .Where(s => s.ManufacturerId == id)
        .OrderBy(s => s.Name)
        .Select(s => new { s.Id, s.Name })
        .ToListAsync();

    return Results.Ok(series);
});

app.MapGet("/api/series/{id:int}/models",
    async (int id, ToolScanDbContext db) =>
{
    var models = await db.ToolModels
        .AsNoTracking()
        .Where(m => m.SeriesId == id)
        .OrderBy(m => m.Name)
        .Select(m => new { m.Id, m.Name })
        .ToListAsync();

    return Results.Ok(models);
});

app.Run();

