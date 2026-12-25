const vscode = require("vscode");
const { LanguageClient, RevealOutputChannelOn } = require("vscode-languageclient/node");

const { analysis } = require("./analysis.cjs");

let client;
let queue = Promise.resolve();
let stopping = false;

async function stop() {
  const previous = client;
  client = undefined;
  if (previous) await previous.dispose();
}

function activate(context) {
  const output = vscode.window.createOutputChannel("Taipan");
  const watcher = vscode.workspace.createFileSystemWatcher("**/*.tp");
  const manifest = vscode.workspace.createFileSystemWatcher("**/Hiss.toml");
  const insights = analysis(context, output, watcher, () => client);
  const restart = () => {
    insights.reset();
    queue = queue.then(async () => {
      await stop();
      if (stopping || !vscode.workspace.isTrusted) return;
      const config = vscode.workspace.getConfiguration("taipan");
      if (!config.get("lsp.enabled", true)) return;
      const command = config.get("hiss.path", "hiss");
      const folder = vscode.workspace.workspaceFolders?.[0];
      client = new LanguageClient("taipan", "Taipan", {
        command, args: ["lsp"], options: { cwd: folder?.uri.fsPath, shell: false }
      }, {
        documentSelector: [{ language: "taipan", scheme: "file" }],
        middleware: insights.middleware,
        synchronize: { fileEvents: watcher },
        outputChannel: output,
        revealOutputChannelOn: RevealOutputChannelOn.Never,
        initializationFailedHandler: () => false
      });
      await client.start();
    }).catch(error => {
      output.appendLine("Cannot start hiss lsp. Check taipan.hiss.path and taipan-fang. " + error.message);
    });
    return queue;
  };
  context.subscriptions.push(output, watcher, manifest,
    manifest.onDidCreate(restart), manifest.onDidDelete(restart), manifest.onDidChange(restart),
    vscode.commands.registerCommand("taipan.restartServer", restart),
    vscode.workspace.onDidGrantWorkspaceTrust(restart),
    vscode.workspace.onDidChangeWorkspaceFolders(restart),
    vscode.workspace.onDidChangeConfiguration(event => {
      if (event.affectsConfiguration("taipan.hiss.path") || event.affectsConfiguration("taipan.lsp.enabled")) restart();
    }));
  return restart();
}

async function deactivate() {
  stopping = true;
  await queue;
  await stop();
}

module.exports = { activate, deactivate };
