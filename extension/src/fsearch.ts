import { execFile, spawn } from "node:child_process";
import { existsSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";

const BUS_NAME = "io.github.cboxdoerfer.FSearch";
const OBJECT = "/io/github/cboxdoerfer/FSearch/Search";
const INTERFACE = "io.github.cboxdoerfer.FSearch.Search";
const START_SCRIPT = join(homedir(), ".local/lib/vicinae-fsearch/start.sh");

export type Kind = "all" | "files" | "folders";
export type Entry = { path: string; isFolder: boolean; size: number; modified: number };
export type Reply = { total: number; entries: Entry[] };

/** cancelled: a newer search replaced this one. starting: running, index not loaded yet. */
export type Problem = "cancelled" | "starting" | "not-running" | "wrong-version" | "failed";

export class SearchError extends Error {
  constructor(
    readonly problem: Problem,
    message: string,
  ) {
    super(message);
  }
}

function classify(message: string): Problem {
  if (/cancelled/i.test(message)) return "cancelled";
  if (/not ready/i.test(message)) return "starting";
  // dbus-broker says "Destination does not exist", dbus-daemon says 'Name "..." does not exist'.
  if (/(destination|name ".*") does not exist|not provided|not activatable/i.test(message)) return "not-running";
  // The normal FSearch answers on the bus too, but has no search service.
  if (/object does not exist|no such (interface|object|method)|unknown (object|interface|method)/i.test(message)) return "wrong-version";
  return "failed";
}

export function search(text: string, limit: number, kind: Kind): Promise<Reply> {
  const args = ["--user", "--json=short", "--auto-start=no", "--timeout=15", "--", "call"];
  args.push(BUS_NAME, OBJECT, INTERFACE, "Query", "sus", text, String(limit), kind);

  return new Promise((resolve, reject) => {
    execFile("busctl", args, { maxBuffer: 32 * 1024 * 1024 }, (error, stdout, stderr) => {
      if (error) {
        const message = stderr.trim() || error.message;
        reject(new SearchError(classify(message), message));
        return;
      }
      try {
        const [total, rows] = JSON.parse(stdout).data as [number, [string, boolean, number, number][]];
        resolve({
          total,
          entries: rows.map(([path, isFolder, size, modified]) => ({ path, isFolder, size, modified })),
        });
      } catch (parseError) {
        reject(new SearchError("failed", String(parseError)));
      }
    });
  });
}

/** Start FSearch in the background, without a window. */
export function startFSearch() {
  if (existsSync(START_SCRIPT)) spawn(START_SCRIPT, { detached: true, stdio: "ignore" }).unref();
}

/** Open the FSearch window, already searching for the text. */
export function openWindow(text: string) {
  spawn(START_SCRIPT, ["--window", ...(text ? [`--search=${text}`] : [])], { detached: true, stdio: "ignore" }).unref();
}
