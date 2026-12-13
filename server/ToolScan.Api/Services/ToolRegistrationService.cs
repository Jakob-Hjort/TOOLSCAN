using Microsoft.EntityFrameworkCore;
using ToolScan.Api.Data;
using ToolScan.Api.Models;

namespace ToolScan.Api.Services;

public class ToolRegistrationService
{
    private readonly ToolScanDbContext _db;

    public ToolRegistrationService(ToolScanDbContext db)
    {
        _db = db;
    }

    public async Task<(Tool? Tool, string Status)> RegisterAsync(
    CreateToolRequest request)
{
    if (request.RegistrationId == Guid.Empty ||
        string.IsNullOrWhiteSpace(request.BluetoothAddress) ||
        string.IsNullOrWhiteSpace(request.AddressType))
    {
        return (null, "invalid_data");
    }

    // Kontrollér om registreringen allerede findes
    var existingTool = await _db.Tools
        .AsNoTracking()
        .FirstOrDefaultAsync(t =>
            t.RegistrationId == request.RegistrationId);

    if (existingTool != null)
        return (existingTool, "already_registered");

    // Find den valgte værktøjsmodel
    var model = await _db.ToolModels
        .Include(m => m.Series)
        .ThenInclude(s => s.Manufacturer)
        .FirstOrDefaultAsync(m =>
            m.Id == request.ToolModelId);

    if (model == null)
        return (null, "model_not_found");

    // Gem værktøjet
    var tool = new Tool
    {
        RegistrationId = request.RegistrationId,
        ToolModelId = model.Id,
        Manufacturer = model.Series.Manufacturer.Name,
        Model = model.Name,
        BluetoothAddress = request.BluetoothAddress,
        AddressType = request.AddressType,
        RegisteredAt = DateTime.UtcNow
    };

    _db.Tools.Add(tool);

    try
    {
        await _db.SaveChangesAsync();
        return (tool, "created");
    }
    catch (DbUpdateException)
    {
        _db.Entry(tool).State = EntityState.Detached;   

        // En anden forespørgsel kan have gemt samme ID samtidig
        var savedTool = await _db.Tools
            .AsNoTracking()
            .FirstOrDefaultAsync(t =>
                t.RegistrationId == request.RegistrationId);

        if (savedTool != null)
            return (savedTool, "already_registered");

        throw;
    }
}
}