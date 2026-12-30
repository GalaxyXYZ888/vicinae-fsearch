import { Action, ActionPanel, Icon, type LaunchProps, List, closeMainWindow } from "@vicinae/api";
import { homedir } from "node:os";
import { basename, dirname, extname } from "node:path";
import { useEffect, useRef, useState } from "react";
import { type Entry, type Kind, type Problem, type Reply, SearchError, openWindow, search, startFSearch } from "./fsearch";

const PAGES = [100, 300, 1000]; // 1000 is the most the service returns
const RETRY_MS = 700;
const IMAGES = new Set([".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg", ".bmp", ".avif"]);

const count = new Intl.NumberFormat("en-GB");
const date = new Intl.DateTimeFormat("en-GB", { day: "numeric", month: "short", year: "numeric" });
const dateTime = new Intl.DateTimeFormat("en-GB", { dateStyle: "medium", timeStyle: "short" });

const shorten = (path: string) => {
  const home = homedir();
  return path === home || path.startsWith(`${home}/`) ? `~${path.slice(home.length)}` : path;
};

const formatSize = (bytes: number) => {
  const units = ["B", "KB", "MB", "GB", "TB"];
  let unit = 0;
  while (bytes >= 1000 && unit < units.length - 1) {
    bytes /= 1000;
    unit++;
  }
  return `${unit === 0 || bytes >= 100 ? Math.round(bytes) : bytes.toFixed(1)} ${units[unit]}`;
};

const MESSAGES: Record<Exclude<Problem, "cancelled">, { title: string; description: string }> = {
  starting: { title: "FSearch is starting", description: "It is loading its index, results show up by themselves" },
  "not-running": { title: "Starting FSearch", description: "Results show up by themselves in a few seconds" },
  "wrong-version": {
    title: "The normal FSearch is running",
    description: "Quit it with Ctrl+Q, the version with search support then starts by itself",
  },
  failed: { title: "The search failed", description: "" },
};

function Preview({ entry }: { entry: Entry }) {
  const isImage = !entry.isFolder && IMAGES.has(extname(entry.path).toLowerCase());
  return (
    <List.Item.Detail
      markdown={isImage ? `![](${encodeURI(`file://${entry.path}`).replace(/[()#?]/g, encodeURIComponent)})` : undefined}
      metadata={
        <List.Item.Detail.Metadata>
          <List.Item.Detail.Metadata.Label title="Name" text={basename(entry.path)} />
          <List.Item.Detail.Metadata.Label title="Folder" text={shorten(dirname(entry.path))} />
          <List.Item.Detail.Metadata.Label title="Size" text={formatSize(entry.size)} />
          <List.Item.Detail.Metadata.Label title="Changed" text={dateTime.format(entry.modified * 1000)} />
        </List.Item.Detail.Metadata>
      }
    />
  );
}

export default function Command({ fallbackText }: LaunchProps) {
  const [text, setText] = useState(fallbackText ?? "");
  const [kind, setKind] = useState<Kind>("all");
  const [page, setPage] = useState(0);
  const [attempt, setAttempt] = useState(0);
  const [reply, setReply] = useState<Reply>();
  const [problem, setProblem] = useState<{ kind: Exclude<Problem, "cancelled">; message: string }>();
  const [loading, setLoading] = useState(true);
  const [preview, setPreview] = useState(false);
  const started = useRef(false);

  useEffect(() => {
    let current = true;
    let retry: NodeJS.Timeout | undefined;
    setLoading(true);

    search(text, PAGES[page], kind).then(
      (result) => {
        if (!current) return;
        setReply(result);
        setProblem(undefined);
        setLoading(false);
      },
      (error: SearchError) => {
        if (!current) return;
        if (error.problem !== "cancelled") {
          setReply(undefined);
          setProblem({ kind: error.problem, message: error.message });
        }
        if (error.problem === "failed") {
          setLoading(false);
          return;
        }
        if (error.problem === "not-running" && !started.current) {
          started.current = true;
          startFSearch();
        }
        retry = setTimeout(() => setAttempt((n) => n + 1), RETRY_MS);
      },
    );

    return () => {
      current = false;
      clearTimeout(retry);
    };
  }, [text, kind, page, attempt]);

  const changeText = (value: string) => {
    setText(value);
    setPage(0);
  };

  const showWindow = (
    <Action
      title="Open in FSearch Window"
      icon={Icon.AppWindow}
      shortcut={{ modifiers: ["ctrl", "shift"], key: "f" }}
      onAction={() => {
        openWindow(text);
        closeMainWindow();
      }}
    />
  );

  const entries = reply?.entries ?? [];
  const total = reply?.total ?? 0;
  const sectionTitle = text.trim() ? `${count.format(total)} ${total === 1 ? "result" : "results"}` : "Recently changed";
  const hasMore = page < PAGES.length - 1 && total > entries.length;

  return (
    <List
      filtering={false}
      isLoading={loading}
      isShowingDetail={preview && entries.length > 0}
      searchText={fallbackText}
      searchBarPlaceholder="Search every file and folder..."
      onSearchTextChange={changeText}
      pagination={{ hasMore, onLoadMore: () => setPage((n) => Math.min(n + 1, PAGES.length - 1)) }}
      searchBarAccessory={
        <List.Dropdown
          tooltip="What to search"
          defaultValue="all"
          onChange={(value) => {
            setKind(value as Kind);
            setPage(0);
          }}
        >
          <List.Dropdown.Item title="Everything" value="all" />
          <List.Dropdown.Item title="Files" value="files" />
          <List.Dropdown.Item title="Folders" value="folders" />
        </List.Dropdown>
      }
    >
      {problem ? (
        <List.EmptyView
          icon={problem.kind === "failed" ? Icon.Warning : Icon.MagnifyingGlass}
          title={MESSAGES[problem.kind].title}
          description={MESSAGES[problem.kind].description || problem.message}
        />
      ) : (
        <List.EmptyView
          icon={Icon.MagnifyingGlass}
          title={loading ? "Searching" : text.trim() ? "Nothing found" : "No files yet"}
          description={
            loading
              ? ""
              : text.trim()
                ? "Try part of the name, *.pdf, or a path such as Documents/notes"
                : "Choose the folders to index in FSearch, under Edit > Preferences > Database"
          }
          actions={<ActionPanel>{showWindow}</ActionPanel>}
        />
      )}
      {entries.length > 0 && (
        <List.Section title={sectionTitle}>
          {entries.map((entry) => {
            const name = basename(entry.path) || "/";
            return (
              <List.Item
                key={entry.path}
                id={entry.path}
                title={name}
                subtitle={preview ? undefined : shorten(dirname(entry.path))}
                icon={{ fileIcon: entry.path }}
                accessories={
                  preview
                    ? undefined
                    : [...(entry.isFolder ? [] : [{ text: formatSize(entry.size) }]), { text: date.format(entry.modified * 1000) }]
                }
                detail={preview ? <Preview entry={entry} /> : undefined}
                actions={
                  <ActionPanel>
                    <Action.Open title="Open" target={entry.path} />
                    <Action.ShowInFinder title="Show in Folder" path={entry.path} select />
                    <Action.OpenWith title="Open With..." path={entry.path} />
                    <Action.CopyToClipboard title="Copy Path" content={entry.path} shortcut={{ modifiers: ["ctrl", "shift"], key: "c" }} />
                    <Action.CopyToClipboard title="Copy Name" content={name} shortcut={{ modifiers: ["ctrl", "shift"], key: "n" }} />
                    <Action
                      title={preview ? "Hide Preview" : "Show Preview"}
                      icon={Icon.Eye}
                      shortcut={{ modifiers: ["ctrl"], key: "d" }}
                      onAction={() => setPreview((shown) => !shown)}
                    />
                    {showWindow}
                    <Action.Trash title="Move to Trash" paths={entry.path} onTrash={() => setAttempt((n) => n + 1)} />
                  </ActionPanel>
                }
              />
            );
          })}
        </List.Section>
      )}
    </List>
  );
}
