# Free Pascal SDK quickstart

Compile with `fpc -Fu/path/to/sdk/pascal inspect.pas`. Use a separate
connection per thread. The unit needs the standard RTL socket units.

```pascal
program inspect;
{$mode objfpc}{$H+}
uses SysUtils, altirra_bridge;
var
  a: TAltirraBridge;
  report: String;
begin
  a := TAltirraBridge.Create;
  try
    a.TimeoutMs := 30000;
    a.ConnectTokenFile(ParamStr(1));
    a.Pause;
    report := a.RunUntil(120, $207A, '$80:2', True, 8);
    WriteLn(a.ExtractString(report, 'reason'));
    WriteLn(report);
  finally
    a.Free;
  end;
end.
```

Replace the example PC and zero-page range with addresses from your program.
Use `-1` for no PC target. Use `RunFramesAndWait(N)` for a frame-only run.
`Frame(N)` returns immediately and `FrameStatus` retrieves its completion.

- The compound command temporarily records history. To query longer
  traces enable history before running and use
  `HistoryEx(16, True, 'pc,op,ea', $2000, $3000)`.
- For `MemSearchPage('2059e4', 0, 65536, 16)`, pass the returned
  `next_start` as the second argument until it is null.
- Save `ExtractInt(report, 'session_id')` after `report := a.ProfileStart`.
  Pass it to `ProfileStop(id)` and `ProfileDump(20, id)`. Repeated dumps
  are safe. Use `ProfileStatus` to check who owns the current capture.
- A timeout raises `EBridgeTimeout` and closes the socket. Reconnect and
  verify the current state before sending another command.
