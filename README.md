# enseash — TP de synthèse « Ensea in the Shell »

ENSEA, 2ᵉ année, Majeure Informatique. Micro-shell qui lance des commandes et affiche, dans le prompt, leur code de sortie (ou le signal qui les a tuées) et leur temps d'exécution.

## Compilation et lancement

```bash
make            # compile le shell final (enseash) et un binaire par question (q1 … q9)
./enseash
make clean
```

Chaque question a son propre fichier (`q1.c` … `q9.c`), copié depuis la question précédente puis modifié. `enseash` est construit à partir de `q9.c`, la version finale.

## Contraintes du sujet respectées

- Aucun `printf` : toutes les sorties passent par `write` (fonction `write_str`). `snprintf` sert seulement à formater dans un tampon, qui est ensuite écrit avec `write`.
- Chaînes de caractères : `strnlen`, `strncmp`, `strncpy` (fonctions `strn…`).
- Pas de `system` : chaque commande passe par `fork` + `execvp`.
- Pas de nombres magiques : toutes les constantes sont des `#define` nommés.
- Code et commentaires en anglais, découpage en fonctions courtes.

## Question par question

### Q1 — Message d'accueil
On écrit le message d'accueil, puis le prompt `enseash % `, avec `write`.

### Q2 — Boucle REPL
`read_line` lit l'entrée octet par octet jusqu'au `\n`. Une lecture « en bloc » pourrait renvoyer plusieurs lignes d'un coup quand l'entrée vient d'un pipe ou d'un fichier. Le processus fils exécute la commande avec `execlp`, et le père l'attend avec `waitpid`. Si `exec` échoue, le fils se termine avec le code 127, comme dans bash.

### Q3 — `exit` et Ctrl+D
Ctrl+D se traduit par un `read` qui renvoie 0 (fin de fichier). La commande `exit` se reconnaît avec `strncmp` (comparaison qui inclut le `\0`, donc `exit` est reconnu mais pas `exitx`). Dans les deux cas, le shell affiche `Bye bye...` et se termine.

### Q4 — Code de retour ou signal
On analyse le `status` renvoyé par `waitpid` :
- `WIFEXITED` → `[exit:N]` avec `WEXITSTATUS`,
- `WIFSIGNALED` → `[sign:N]` avec `WTERMSIG`.

### Q5 — Temps d'exécution
Deux appels à `clock_gettime(CLOCK_MONOTONIC)`, l'un avant le `fork` et l'autre après le `wait`. On utilise `CLOCK_MONOTONIC` plutôt que `CLOCK_REALTIME` parce qu'il ne bouge pas si l'heure système change. Prompt obtenu : `[exit:0|10ms]`.

### Q6 — Commandes avec arguments
La ligne est découpée avec `strtok_r` (séparateurs : espace et tabulation) dans un tableau `argv` terminé par `NULL`, puis exécutée avec `execvp`, qui cherche la commande dans le `PATH`.

### Q7 — Redirections `<` et `>`
Lors de l'analyse, `<` et `>` prennent le mot suivant comme nom de fichier (structure `struct command`). Dans le fils, avant `execvp`, on ouvre le fichier (`O_RDONLY` pour `<` ; `O_WRONLY | O_CREAT | O_TRUNC`, mode 0644, pour `>`), puis `dup2` le place sur `stdin` ou `stdout`. Un nom de fichier manquant provoque une erreur de syntaxe.

### Q8 — Pipes `|`
La ligne est découpée en une suite de commandes (`struct pipeline`, jusqu'à 16 commandes et pas seulement 2). Pour chaque commande sauf la dernière, on crée un `pipe` ; dans le fils, `dup2` relie la sortie de cette commande à l'entrée de la suivante.
Point important : le père ferme les extrémités dont il n'a plus besoin. Sinon, la dernière commande (par exemple `wc`) ne reçoit jamais la fin de fichier et reste bloquée. Le statut affiché est celui de la dernière commande, comme dans bash.

### Q9 — Arrière-plan `&`
- **a) Structure de données** : `struct job` (numéro, pids de tous les processus du pipeline, statut, heures de début et de fin, ligne de commande). Les jobs sont rangés dans un tableau de 16 cases.
- **b) Attente non bloquante** : un gestionnaire de `SIGCHLD` appelle `wait4(pid, &status, WNOHANG, NULL)` uniquement sur les pids des jobs en arrière-plan.
- **c) Affichage** : au lancement, `[1] 3656` puis le prompt `enseash [1&] %`. À la fin du job, le message `[1]+ Ended: sleep 10 &` s'affiche avant le prompt suivant, et ce prompt montre le statut et la durée du job.
- **d) Correction des temps (`wait4`)** : au premier plan, on attend chaque pid précis avec `wait4(pid, …)` et non avec `wait()`. Un `wait()` pourrait récupérer un job d'arrière-plan qui se termine au même moment, ce qui fausserait le statut et la durée affichés. De plus, l'heure de fin d'un job est notée dans le gestionnaire de signal, au moment où il se termine vraiment, et non au moment où l'utilisateur appuie sur Entrée. Exemple : `sleep 1 &` affiche toujours environ 1 s, même si le prompt suivant n'apparaît que 30 s plus tard.

Pour éviter une condition de course, `SIGCHLD` est bloqué pendant le lancement et l'enregistrement d'un job. Sans cela, une commande très courte pourrait se terminer avant que le gestionnaire connaisse ses pids. Le fils débloque `SIGCHLD` avant `exec`, car le masque des signaux est conservé à travers `exec`. Le drapeau `SA_RESTART` relance automatiquement le `read` du prompt quand il est interrompu par le signal.

## Exemple de session

```
$ ./enseash
Bienvenue dans le Shell ENSEA.
Pour quitter, tapez 'exit'.
enseash % ls > filelist.txt
enseash [exit:0|1ms] % wc -l < filelist.txt
21
enseash [exit:0|1ms] % ls | wc -l
21
enseash [exit:0|2ms] % sleep 10 &
[1] 3656
enseash [1&] %
[1]+ Ended: sleep 10 &
enseash [exit:0|10.002s] % exit
Bye bye...
```

## Limites connues

- Les symboles `<`, `>` et `|` doivent être entourés d'espaces (`ls > f`, pas `ls>f`). Le `&` final, lui, peut être collé (`sleep 10&`).
- Pas de guillemets, de variables d'environnement, ni de `>>` ou `2>`.
- Le message de fin d'un job s'affiche au prompt suivant (comme dans bash), et non pendant la saisie.
