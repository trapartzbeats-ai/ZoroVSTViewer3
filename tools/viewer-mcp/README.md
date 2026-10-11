# Zoro VST Viewer MCP adapter

1. Start the viewer with the control port: `"Zoro VST Viewer.exe" --control` (default 127.0.0.1:47615; `--control=PORT` to change).
2. Add this to your Claude desktop MCP settings (claude_desktop_config.json), adjusting the path:

```json
{
  "mcpServers": {
    "zoro-viewer": {
      "command": "python",
      "args": ["D:\\Projects\\ZoroVSTViewer\\tools\\viewer-mcp\\server.py"]
    }
  }
}
```

Tools: viewer_ping, viewer_library, viewer_add_folder, viewer_open_plugin, viewer_play, viewer_state,
viewer_tab, viewer_dock, viewer_drawer, viewer_save_report, viewer_screenshot.
The control port only listens on localhost and is off unless `--control` is passed.
