{ Run against a private, already booted Bridge server. }
program inspect_example;
{$MODE OBJFPC}{$H+}
uses SysUtils, altirra_bridge;
var
  Bridge: TAltirraBridge;
  Id: LongWord;
  Capture: String;
begin
  if ParamCount <> 1 then
  begin
    WriteLn(StdErr, 'usage: 05_inspect <token-file>');
    Halt(2);
  end;
  Bridge := TAltirraBridge.Create;
  try
    Bridge.TimeoutMs := 30000;
    Bridge.ConnectTokenFile(ParamStr(1));
    Bridge.Pause;
    WriteLn(Bridge.RunFramesAndWait(1));
    { Check two bytes in zero page and collect the last four instructions. }
    WriteLn(Bridge.RunUntil(2, -1, '$80:2', False, 4));
    WriteLn(Bridge.MemSearchPage('00', 0, 256, 4));
    Capture := Bridge.ProfileStart;
    Id := Bridge.ExtractInt(Capture, 'session_id');
    try
      WriteLn(Bridge.RunFramesAndWait(1));
    finally
      Bridge.ProfileStop(Id);
    end;
    WriteLn(Bridge.ProfileDump(3, Id));
  finally
    Bridge.Free;
  end;
end.
