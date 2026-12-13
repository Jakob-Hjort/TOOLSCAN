using System;
using Microsoft.EntityFrameworkCore.Migrations;

#nullable disable

namespace ToolScan.Api.Migrations
{
    /// <inheritdoc />
    public partial class AddRegistrationId : Migration
    {
        /// <inheritdoc />
        protected override void Up(MigrationBuilder migrationBuilder)
        {
            migrationBuilder.AddColumn<Guid>(
                name: "RegistrationId",
                table: "Tools",
                type: "TEXT",
                nullable: true);

            migrationBuilder.CreateIndex(
                name: "IX_Tools_RegistrationId",
                table: "Tools",
                column: "RegistrationId",
                unique: true);
        }

        /// <inheritdoc />
        protected override void Down(MigrationBuilder migrationBuilder)
        {
            migrationBuilder.DropIndex(
                name: "IX_Tools_RegistrationId",
                table: "Tools");

            migrationBuilder.DropColumn(
                name: "RegistrationId",
                table: "Tools");
        }
    }
}
