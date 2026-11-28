/*
 * ============================================================================
 *  INTERACTIVE STORY PATH EXPLORER                (Data Structures Lab Project)
 *  FAST-NUCES Karachi | BSCS | Section 3E
 * ============================================================================
 *  Single-file console application.  Compile and run:
 *
 *      g++ StoryExplorer.cpp -o story
 *      ./story            (Windows: story.exe)
 *
 *  Written in plain C++98-style code (NULL, no auto, no STL containers) so it
 *  builds in Dev-C++, MinGW and VS Code alike.  Only <iostream> and <string>.
 *
 *  FILE LAYOUT
 *   1. Configuration constants and enums
 *   2. StoryState        - score + flags + items (a copyable VALUE type)
 *   3. Condition/Effect  - rules attached to choices
 *   4. ChoiceNode        - one outgoing edge (linked-list node)
 *   5. Scene             - one vertex; owns its linked list of choices
 *   6. StoryGraph        - directed graph, adjacency lists, owns all scenes
 *   7. Display helpers
 *   8. HistoryStack      - custom linked-list stack (undo / rewind)
 *   9. SearchQueue       - custom linked-list queue (BFS)
 *  10. StateSet          - hash set of visited (scene, state) pairs
 *  11. StoryPlayer       - PLAY MODE logic
 *  12. StoryAnalyzer     - ANALYZER MODE (DFS, backtracking, BFS)
 *  13. Story content     - the ONLY story-specific code (engine is generic)
 *  14. Console input, Menu, self-tests, main()
 *
 *  OWNERSHIP SUMMARY (who deletes what)
 *   StoryGraph   owns every Scene (new in addScene, delete in destructor)
 *   Scene        owns its ChoiceNode chain (deleted in ~Scene)
 *   HistoryStack owns its HistoryNodes
 *   StateSet     owns its StateNodes
 *   SearchQueue  owns only its QueueNodes; SearchNodes are owned by a pool list
 *   StoryPlayer  owns its HistoryStack, only BORROWS the graph
 *   StoryAnalyzer only BORROWS the graph (const), owns two small arrays
 *   Menu         owns the StoryGraph it is currently using
 *  Classes that own memory have a private copy constructor / operator= so an
 *  accidental copy (and therefore a double delete) is a compile error.
 * ============================================================================
 */

#include <iostream>
#include <string>
using namespace std;

// ============================================================================
// 1. CONFIGURATION
// ============================================================================
const int MAX_FLAGS = 8;                 // boolean story flags
const int MAX_ITEMS = 8;                 // collectible items / clues
const int MAX_CONDITIONS = 3;            // conditions per choice
const int MAX_EFFECTS = 4;               // effects per choice
const int SCORE_MIN = 0;                 // score is clamped to this range so the
const int SCORE_MAX = 100;               //   number of possible states is finite
const int MAX_PATH_DEPTH = 40;           // deepest path the path printer allows
const int MAX_PATH_NODES = 300000;       // work limit for path enumeration
const int MAX_PATHS_TO_PRINT = 25;       // how many complete paths to print
const int MAX_TREE_LINES = 150;          // output limit for the decision tree
const int MAX_STATES_FOR_LOCK_ANALYSIS = 6000;
const int HASH_BUCKETS = 1009;           // buckets of the visited-state hash set
const int MAX_ENDINGS = 30;              // endings tracked with a bitmask
const int MAX_REPLAY_LENGTH = 200;

enum ConditionType {
    COND_HAS_ITEM, COND_LACKS_ITEM, COND_FLAG_SET, COND_FLAG_CLEAR,
    COND_MIN_SCORE, COND_MAX_SCORE
};
enum EffectType {
    EFF_ADD_SCORE, EFF_GIVE_ITEM, EFF_REMOVE_ITEM, EFF_SET_FLAG, EFF_CLEAR_FLAG
};
enum ChooseResult {
    CHOOSE_OK, CHOOSE_BAD_NUMBER, CHOOSE_LOCKED, CHOOSE_BROKEN_LINK,
    CHOOSE_AT_ENDING, CHOOSE_NOT_STARTED
};

// Small helper: int -> string without needing <sstream>.
string intToString(int value) {
    if (value == 0) return "0";
    bool negative = value < 0;
    if (negative) value = -value;
    string digits = "";
    while (value > 0) {
        digits = string(1, (char)('0' + value % 10)) + digits;
        value = value / 10;
    }
    if (negative) digits = "-" + digits;
    return digits;
}

// ============================================================================
// 2. STORY STATE
// ============================================================================
// A plain VALUE type: only ints and fixed-size arrays, no pointers.
// Therefore   StoryState copy = original;   is a complete, independent copy.
// That one property makes undo and backtracking reliable:
//   saved = state;  ...change state...  state = saved;   // everything restored
struct StoryState {
    int score;
    bool flags[MAX_FLAGS];
    bool items[MAX_ITEMS];

    StoryState() { reset(); }

    void reset() {
        score = 0;
        for (int i = 0; i < MAX_FLAGS; i++) flags[i] = false;
        for (int i = 0; i < MAX_ITEMS; i++) items[i] = false;
    }

    bool equals(const StoryState& other) const {
        if (score != other.score) return false;
        for (int i = 0; i < MAX_FLAGS; i++)
            if (flags[i] != other.flags[i]) return false;
        for (int i = 0; i < MAX_ITEMS; i++)
            if (items[i] != other.items[i]) return false;
        return true;
    }

    // Packs the state into one number (used by the hash set).
    unsigned long hashValue() const {
        unsigned long flagBits = 0, itemBits = 0;
        for (int i = 0; i < MAX_FLAGS; i++) if (flags[i]) flagBits |= (1UL << i);
        for (int i = 0; i < MAX_ITEMS; i++) if (items[i]) itemBits |= (1UL << i);
        unsigned long h = (unsigned long)score;
        h = h * 1000003UL + flagBits;
        h = h * 1000003UL + itemBits;
        return h;
    }
};

// ============================================================================
// 3. CONDITIONS AND EFFECTS
// ============================================================================
struct Condition {
    int type;    // a ConditionType
    int index;   // which item / flag (unused for score conditions)
    int value;   // score threshold (unused for item / flag conditions)
    Condition() : type(COND_HAS_ITEM), index(0), value(0) {}
};

struct Effect {
    int type;    // an EffectType
    int index;
    int value;
    Effect() : type(EFF_ADD_SCORE), index(0), value(0) {}
};

bool conditionHolds(const Condition& c, const StoryState& s) {
    switch (c.type) {
    case COND_HAS_ITEM:   return s.items[c.index];
    case COND_LACKS_ITEM: return !s.items[c.index];
    case COND_FLAG_SET:   return s.flags[c.index];
    case COND_FLAG_CLEAR: return !s.flags[c.index];
    case COND_MIN_SCORE:  return s.score >= c.value;
    case COND_MAX_SCORE:  return s.score <= c.value;
    }
    return false;
}

void applyOneEffect(const Effect& e, StoryState& s) {
    switch (e.type) {
    case EFF_ADD_SCORE:
        s.score += e.value;
        if (s.score > SCORE_MAX) s.score = SCORE_MAX;   // clamp
        if (s.score < SCORE_MIN) s.score = SCORE_MIN;
        break;
    case EFF_GIVE_ITEM:   s.items[e.index] = true;  break;
    case EFF_REMOVE_ITEM: s.items[e.index] = false; break;
    case EFF_SET_FLAG:    s.flags[e.index] = true;  break;
    case EFF_CLEAR_FLAG:  s.flags[e.index] = false; break;
    }
}

// ============================================================================
// 4. CHOICE NODE  (one directed edge = one node of an adjacency list)
// ============================================================================
struct ChoiceNode {
    int choiceID;                    // globally unique (used by replay)
    string text;
    int destSceneID;                 // edge target (stored as an ID, so many
                                     //   choices may point at the same scene)
    Condition conditions[MAX_CONDITIONS];
    int conditionCount;
    Effect effects[MAX_EFFECTS];
    int effectCount;
    ChoiceNode* next;                // next outgoing choice of the same scene

    ChoiceNode(int id, const string& t, int dest)
        : choiceID(id), text(t), destSceneID(dest),
          conditionCount(0), effectCount(0), next(NULL) {}

    ChoiceNode* addCondition(int type, int index, int value) {
        if (conditionCount >= MAX_CONDITIONS) {
            cerr << "[story data error] too many conditions on choice " << choiceID << endl;
            return this;
        }
        conditions[conditionCount].type = type;
        conditions[conditionCount].index = index;
        conditions[conditionCount].value = value;
        conditionCount++;
        return this;
    }
    ChoiceNode* addEffect(int type, int index, int value) {
        if (effectCount >= MAX_EFFECTS) {
            cerr << "[story data error] too many effects on choice " << choiceID << endl;
            return this;
        }
        effects[effectCount].type = type;
        effects[effectCount].index = index;
        effects[effectCount].value = value;
        effectCount++;
        return this;
    }

    // Readable shortcuts so story data reads like a sentence.
    ChoiceNode* requireItem(int i)     { return addCondition(COND_HAS_ITEM, i, 0); }
    ChoiceNode* requireNoItem(int i)   { return addCondition(COND_LACKS_ITEM, i, 0); }
    ChoiceNode* requireFlag(int i)     { return addCondition(COND_FLAG_SET, i, 0); }
    ChoiceNode* requireNoFlag(int i)   { return addCondition(COND_FLAG_CLEAR, i, 0); }
    ChoiceNode* requireMinScore(int v) { return addCondition(COND_MIN_SCORE, 0, v); }
    ChoiceNode* requireMaxScore(int v) { return addCondition(COND_MAX_SCORE, 0, v); }
    ChoiceNode* addScore(int v)        { return addEffect(EFF_ADD_SCORE, 0, v); }
    ChoiceNode* giveItem(int i)        { return addEffect(EFF_GIVE_ITEM, i, 0); }
    ChoiceNode* removeItem(int i)      { return addEffect(EFF_REMOVE_ITEM, i, 0); }
    ChoiceNode* setFlag(int i)         { return addEffect(EFF_SET_FLAG, i, 0); }
    ChoiceNode* clearFlag(int i)       { return addEffect(EFF_CLEAR_FLAG, i, 0); }
};

// A choice is available only if ALL its conditions hold.
bool choiceIsAvailable(const ChoiceNode* c, const StoryState& s) {
    for (int i = 0; i < c->conditionCount; i++)
        if (!conditionHolds(c->conditions[i], s)) return false;
    return true;
}

// Applies every effect of the choice to the state (the "choose" step).
void applyEffects(const ChoiceNode* c, StoryState& s) {
    for (int i = 0; i < c->effectCount; i++) applyOneEffect(c->effects[i], s);
}

// ============================================================================
// 5. SCENE  (one vertex of the graph)
// ============================================================================
class Scene {
private:
    Scene(const Scene&);              // owns a linked list: copying is forbidden
    Scene& operator=(const Scene&);
public:
    int sceneID;
    string title;
    string description;
    bool hasAlt;                      // alternative text when a condition holds
    string altDescription;
    Condition altCondition;
    bool isEnding;
    string endingName;
    ChoiceNode* choiceHead;           // head of the adjacency list
    int choiceCount;

    Scene(int id, const string& t, const string& d, bool ending, const string& endName)
        : sceneID(id), title(t), description(d), hasAlt(false), isEnding(ending),
          endingName(endName), choiceHead(NULL), choiceCount(0) {}

    // Delete every node of the adjacency list (walk, remember next, delete).
    ~Scene() {
        while (choiceHead != NULL) {
            ChoiceNode* nextNode = choiceHead->next;
            delete choiceHead;
            choiceHead = nextNode;
        }
    }

    // Append at the tail so choices keep the order they were added in.
    ChoiceNode* appendChoice(ChoiceNode* node) {
        if (choiceHead == NULL) {
            choiceHead = node;
        } else {
            ChoiceNode* tail = choiceHead;
            while (tail->next != NULL) tail = tail->next;
            tail->next = node;
        }
        choiceCount++;
        return node;
    }

    // 1-based position in the list (what the player types).
    ChoiceNode* getChoiceByPosition(int position) const {
        ChoiceNode* cur = choiceHead;
        int i = 1;
        while (cur != NULL && i < position) { cur = cur->next; i++; }
        if (position < 1) return NULL;
        return cur;
    }

    ChoiceNode* getChoiceByID(int id) const {
        ChoiceNode* cur = choiceHead;
        while (cur != NULL) {
            if (cur->choiceID == id) return cur;
            cur = cur->next;
        }
        return NULL;
    }

    // An earlier decision can change what a later scene says.
    const string& descriptionFor(const StoryState& s) const {
        if (hasAlt && conditionHolds(altCondition, s)) return altDescription;
        return description;
    }
};

// ============================================================================
// 6. STORY GRAPH  (directed graph with linked-list adjacency lists)
// ============================================================================
class StoryGraph {
private:
    Scene** scenes;                   // dynamic array of POINTERS to scenes
    int sceneCount;
    int capacity;
    int startSceneID;
    int nextChoiceID;
    string itemNames[MAX_ITEMS];
    int itemNameCount;
    string flagNames[MAX_FLAGS];
    int flagNameCount;

    StoryGraph(const StoryGraph&);    // owns memory: copying is forbidden
    StoryGraph& operator=(const StoryGraph&);

    void grow() {                     // double the array, copy the pointers
        int newCapacity = capacity * 2;
        Scene** bigger = new Scene*[newCapacity];
        for (int i = 0; i < sceneCount; i++) bigger[i] = scenes[i];
        delete[] scenes;
        scenes = bigger;
        capacity = newCapacity;
    }

public:
    StoryGraph()
        : sceneCount(0), capacity(8), startSceneID(-1), nextChoiceID(1),
          itemNameCount(0), flagNameCount(0) {
        scenes = new Scene*[capacity];
    }

    ~StoryGraph() {
        for (int i = 0; i < sceneCount; i++) delete scenes[i];   // each Scene frees its choices
        delete[] scenes;
    }

    // ---- building the story ----
    int addItemName(const string& name) {
        if (itemNameCount >= MAX_ITEMS) return -1;
        itemNames[itemNameCount] = name;
        return itemNameCount++;
    }
    int addFlagName(const string& name) {
        if (flagNameCount >= MAX_FLAGS) return -1;
        flagNames[flagNameCount] = name;
        return flagNameCount++;
    }

    bool addScene(int id, const string& title, const string& description,
                  bool isEnding, const string& endingName = "") {
        if (findSceneIndex(id) >= 0) {
            cerr << "[story data error] duplicate scene id " << id << endl;
            return false;
        }
        if (sceneCount == capacity) grow();
        scenes[sceneCount] = new Scene(id, title, description, isEnding, endingName);
        sceneCount++;
        return true;
    }

    void setStart(int id) { startSceneID = id; }

    bool setAltDescription(int sceneID, const string& text, int condType, int index, int value) {
        Scene* s = findScene(sceneID);
        if (s == NULL) return false;
        s->hasAlt = true;
        s->altDescription = text;
        s->altCondition.type = condType;
        s->altCondition.index = index;
        s->altCondition.value = value;
        return true;
    }

    // Adds an edge. The destination is NOT required to exist yet (so scenes
    // can be added in any order); the analyzer reports broken links.
    ChoiceNode* addChoice(int fromSceneID, const string& text, int destSceneID) {
        Scene* s = findScene(fromSceneID);
        if (s == NULL) {
            cerr << "[story data error] addChoice: no scene " << fromSceneID << endl;
            return NULL;
        }
        ChoiceNode* node = new ChoiceNode(nextChoiceID++, text, destSceneID);
        return s->appendChoice(node);
    }

    // ---- queries ----
    int getSceneCount() const { return sceneCount; }
    int getStartSceneID() const { return startSceneID; }
    int getMaxChoiceID() const { return nextChoiceID - 1; }
    Scene* sceneAt(int index) const { return scenes[index]; }

    // Linear search by ID (O(V)); fine for story-sized graphs.
    int findSceneIndex(int id) const {
        for (int i = 0; i < sceneCount; i++)
            if (scenes[i]->sceneID == id) return i;
        return -1;
    }
    Scene* findScene(int id) const {
        int i = findSceneIndex(id);
        return (i < 0) ? NULL : scenes[i];
    }

    int countEndings() const {
        int n = 0;
        for (int i = 0; i < sceneCount; i++) if (scenes[i]->isEnding) n++;
        return n;
    }
    int countChoices() const {
        int n = 0;
        for (int i = 0; i < sceneCount; i++) n += scenes[i]->choiceCount;
        return n;
    }

    string itemName(int i) const {
        if (i >= 0 && i < itemNameCount) return itemNames[i];
        return "item#" + intToString(i);
    }
    string flagName(int i) const {
        if (i >= 0 && i < flagNameCount) return flagNames[i];
        return "flag#" + intToString(i);
    }
    int getItemNameCount() const { return itemNameCount; }
    int getFlagNameCount() const { return flagNameCount; }
};

// ============================================================================
// 7. DISPLAY HELPERS
// ============================================================================
string describeCondition(const StoryGraph& g, const Condition& c) {
    switch (c.type) {
    case COND_HAS_ITEM:   return "need " + g.itemName(c.index);
    case COND_LACKS_ITEM: return "only if you do NOT have " + g.itemName(c.index);
    case COND_FLAG_SET:   return "requires: " + g.flagName(c.index);
    case COND_FLAG_CLEAR: return "only if NOT: " + g.flagName(c.index);
    case COND_MIN_SCORE:  return "score of at least " + intToString(c.value);
    case COND_MAX_SCORE:  return "score of at most " + intToString(c.value);
    }
    return "?";
}

string describeEffect(const StoryGraph& g, const Effect& e) {
    switch (e.type) {
    case EFF_ADD_SCORE:
        return (e.value >= 0 ? "+" : "") + intToString(e.value) + " score";
    case EFF_GIVE_ITEM:   return "gain " + g.itemName(e.index);
    case EFF_REMOVE_ITEM: return "lose " + g.itemName(e.index);
    case EFF_SET_FLAG:    return "set: " + g.flagName(e.index);
    case EFF_CLEAR_FLAG:  return "clear: " + g.flagName(e.index);
    }
    return "?";
}

void printStateLine(const StoryGraph& g, const StoryState& s) {
    cout << "Score: " << s.score << " | Items: ";
    bool any = false;
    for (int i = 0; i < MAX_ITEMS; i++)
        if (s.items[i]) { cout << (any ? ", " : "") << g.itemName(i); any = true; }
    if (!any) cout << "none";
    cout << " | Flags: ";
    any = false;
    for (int i = 0; i < MAX_FLAGS; i++)
        if (s.flags[i]) { cout << (any ? ", " : "") << g.flagName(i); any = true; }
    if (!any) cout << "none";
    cout << endl;
}

// Lists why a choice is locked, e.g. "need Brass Key; score of at least 60".
string lockedReasons(const StoryGraph& g, const ChoiceNode* c, const StoryState& s) {
    string reasons = "";
    for (int i = 0; i < c->conditionCount; i++) {
        if (!conditionHolds(c->conditions[i], s)) {
            if (reasons != "") reasons += "; ";
            reasons += describeCondition(g, c->conditions[i]);
        }
    }
    return reasons;
}

void printSceneView(const StoryGraph& g, const Scene* sc, const StoryState& s) {
    cout << "\n==============================================================\n";
    cout << " Scene " << sc->sceneID << ": " << sc->title;
    if (sc->isEnding) cout << "   [ENDING]";
    cout << "\n--------------------------------------------------------------\n";
    cout << sc->descriptionFor(s) << "\n";
    cout << "--------------------------------------------------------------\n";
    cout << " "; printStateLine(g, s);
    if (sc->isEnding) {
        cout << "\n *** THE END: " << sc->endingName << " ***   Final score: " << s.score << "\n";
        return;
    }
    if (sc->choiceCount == 0) {
        cout << "\n (This scene has no choices - the story data has a dead end.)\n";
        return;
    }
    cout << "\n What do you do?\n";
    int position = 1;
    for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next, position++) {
        cout << "  " << position << ") " << c->text;
        if (!choiceIsAvailable(c, s))
            cout << "   [LOCKED: " << lockedReasons(g, c, s) << "]";
        cout << "\n";
    }
}

// ============================================================================
// 8. HISTORY STACK  (custom linked-list stack - used for undo / rewind)
// ============================================================================
// Each node stores everything needed to go back ONE step:
//   the scene the player was in, the choice taken, and a full copy of the
//   StoryState BEFORE the choice was applied.
struct HistoryNode {
    int sceneBefore;
    int choiceID;
    StoryState stateBefore;
    HistoryNode* next;                // the node pushed before this one
    HistoryNode() : sceneBefore(0), choiceID(0), next(NULL) {}
};

class HistoryStack {
private:
    HistoryNode* top;
    int count;

    HistoryStack(const HistoryStack&);
    HistoryStack& operator=(const HistoryStack&);

    // Recursion prints the OLDEST node first (its recursive call comes first).
    void printFrom(const HistoryNode* n, int step, const StoryGraph& g) const {
        if (n == NULL) return;
        printFrom(n->next, step - 1, g);
        const Scene* sc = g.findScene(n->sceneBefore);
        const ChoiceNode* c = (sc != NULL) ? sc->getChoiceByID(n->choiceID) : NULL;
        cout << "  " << step << ". ";
        if (sc != NULL) cout << "[" << sc->sceneID << "] " << sc->title;
        if (c != NULL) cout << "  --(" << c->text << ")--> [" << c->destSceneID << "]";
        cout << "   (score before: " << n->stateBefore.score << ")\n";
    }

public:
    HistoryStack() : top(NULL), count(0) {}
    ~HistoryStack() { clear(); }

    bool isEmpty() const { return top == NULL; }
    int size() const { return count; }

    // push: new node points at the old top, then becomes the top.
    void push(int sceneBefore, int choiceID, const StoryState& stateBefore) {
        HistoryNode* node = new HistoryNode();
        node->sceneBefore = sceneBefore;
        node->choiceID = choiceID;
        node->stateBefore = stateBefore;       // deep copy of the whole state
        node->next = top;
        top = node;
        count++;
    }

    // pop: hand the saved data back to the caller, unlink and delete the node.
    bool pop(int& sceneBefore, int& choiceID, StoryState& stateBefore) {
        if (top == NULL) return false;
        HistoryNode* old = top;
        sceneBefore = old->sceneBefore;
        choiceID = old->choiceID;
        stateBefore = old->stateBefore;
        top = old->next;
        delete old;
        count--;
        return true;
    }

    const HistoryNode* peek() const { return top; }

    void clear() {
        while (top != NULL) {
            HistoryNode* nextNode = top->next;
            delete top;
            top = nextNode;
        }
        count = 0;
    }

    void printHistory(const StoryGraph& g) const {
        if (count == 0) { cout << "  (no decisions yet)\n"; return; }
        printFrom(top, count, g);
    }

    // Copies choice IDs oldest-first into out[]; returns how many (or -1 if too many).
    int copyChoicesOldestFirst(int* out, int maxCount) const {
        if (count > maxCount) return -1;
        const HistoryNode* cur = top;
        for (int i = count - 1; i >= 0; i--) {
            out[i] = cur->choiceID;
            cur = cur->next;
        }
        return count;
    }
};

// ============================================================================
// 9. SEARCH QUEUE  (custom linked-list queue - used by BFS)
// ============================================================================
// SearchNode = one point of the BFS: "player is in sceneID with this state".
struct SearchNode {
    int sceneID;
    StoryState state;
    SearchNode* parent;               // how we got here (to rebuild the path)
    int viaChoiceID;                  // choice taken from the parent
    int depth;                        // number of choices so far
    SearchNode* poolNext;             // links ALL nodes so they can be freed
    SearchNode() : sceneID(0), parent(NULL), viaChoiceID(0), depth(0), poolNext(NULL) {}
};

struct QueueNode {
    SearchNode* data;
    QueueNode* next;
};

class SearchQueue {
private:
    QueueNode* front;
    QueueNode* rear;
    int count;

    SearchQueue(const SearchQueue&);
    SearchQueue& operator=(const SearchQueue&);

public:
    SearchQueue() : front(NULL), rear(NULL), count(0) {}
    ~SearchQueue() {                  // frees queue nodes only, NOT the SearchNodes
        while (front != NULL) {
            QueueNode* nextNode = front->next;
            delete front;
            front = nextNode;
        }
    }
    bool isEmpty() const { return front == NULL; }
    int size() const { return count; }

    void enqueue(SearchNode* item) {
        QueueNode* node = new QueueNode;
        node->data = item;
        node->next = NULL;
        if (rear == NULL) { front = rear = node; }
        else { rear->next = node; rear = node; }
        count++;
    }

    SearchNode* dequeue() {
        if (front == NULL) return NULL;
        QueueNode* old = front;
        SearchNode* item = old->data;
        front = old->next;
        if (front == NULL) rear = NULL;
        delete old;
        count--;
        return item;
    }
};

// Creates a SearchNode and links it into the pool (so it is always freed).
SearchNode* makeSearchNode(int sceneID, const StoryState& st, SearchNode* parent,
                           int viaChoice, int depth, SearchNode*& poolHead) {
    SearchNode* n = new SearchNode();
    n->sceneID = sceneID;
    n->state = st;
    n->parent = parent;
    n->viaChoiceID = viaChoice;
    n->depth = depth;
    n->poolNext = poolHead;
    poolHead = n;
    return n;
}

void freeSearchPool(SearchNode*& poolHead) {
    while (poolHead != NULL) {
        SearchNode* nextNode = poolHead->poolNext;
        delete poolHead;
        poolHead = nextNode;
    }
}

// ============================================================================
// 10. STATE SET  (hash table with separate chaining: visited (scene,state))
// ============================================================================
// Why needed: the same scene can be reached with different states, so
// "visited" must mean the pair (scene, state), not just the scene.
struct StateNode {
    int sceneID;
    StoryState state;
    unsigned int value;               // optional payload (used by lock analysis)
    StateNode* next;                  // next node in the same bucket
};

class StateSet {
private:
    StateNode* buckets[HASH_BUCKETS];
    int count;

    StateSet(const StateSet&);
    StateSet& operator=(const StateSet&);

    static int bucketOf(int sceneID, const StoryState& s) {
        unsigned long h = s.hashValue() * 31UL + (unsigned long)sceneID;
        return (int)(h % (unsigned long)HASH_BUCKETS);
    }

public:
    StateSet() : count(0) {
        for (int i = 0; i < HASH_BUCKETS; i++) buckets[i] = NULL;
    }
    ~StateSet() { clear(); }

    int size() const { return count; }

    StateNode* find(int sceneID, const StoryState& s) const {
        StateNode* cur = buckets[bucketOf(sceneID, s)];
        while (cur != NULL) {
            if (cur->sceneID == sceneID && cur->state.equals(s)) return cur;
            cur = cur->next;
        }
        return NULL;
    }
    bool contains(int sceneID, const StoryState& s) const { return find(sceneID, s) != NULL; }

    // Returns true if the pair was NEW, false if it was already present.
    bool insert(int sceneID, const StoryState& s) {
        if (find(sceneID, s) != NULL) return false;
        int b = bucketOf(sceneID, s);
        StateNode* node = new StateNode;
        node->sceneID = sceneID;
        node->state = s;
        node->value = 0;
        node->next = buckets[b];       // insert at the head of the chain
        buckets[b] = node;
        count++;
        return true;
    }

    void clear() {
        for (int i = 0; i < HASH_BUCKETS; i++) {
            while (buckets[i] != NULL) {
                StateNode* nextNode = buckets[i]->next;
                delete buckets[i];
                buckets[i] = nextNode;
            }
        }
        count = 0;
    }
};

// ============================================================================
// 11. STORY PLAYER  (PLAY MODE)
// ============================================================================
class StoryPlayer {
private:
    const StoryGraph* graph;          // borrowed, never deleted here
    int currentSceneID;
    StoryState state;
    HistoryStack history;             // owned
    bool started;

    StoryPlayer(const StoryPlayer&);
    StoryPlayer& operator=(const StoryPlayer&);

public:
    StoryPlayer(const StoryGraph* g) : graph(g), currentSceneID(-1), started(false) {}

    // Switch to another story (or NULL) - forgets the old session.
    void attach(const StoryGraph* g) {
        graph = g;
        history.clear();
        state.reset();
        currentSceneID = -1;
        started = false;
    }

    bool isStarted() const { return started; }
    int stepsTaken() const { return history.size(); }
    int getCurrentSceneID() const { return currentSceneID; }
    const StoryState& getState() const { return state; }
    const HistoryStack& getHistory() const { return history; }

    bool start() {
        if (graph == NULL) return false;
        if (graph->findScene(graph->getStartSceneID()) == NULL) return false;
        history.clear();
        state.reset();
        currentSceneID = graph->getStartSceneID();
        started = true;
        return true;
    }

    const Scene* currentScene() const {
        if (!started || graph == NULL) return NULL;
        return graph->findScene(currentSceneID);
    }

    bool atEnding() const {
        const Scene* sc = currentScene();
        return sc != NULL && sc->isEnding;
    }

    void showScene() const {
        const Scene* sc = currentScene();
        if (sc == NULL) { cout << "No active scene.\n"; return; }
        printSceneView(*graph, sc, state);
    }

    // Take the choice at menu position `position` (1-based).
    int choose(int position) {
        const Scene* sc = currentScene();
        if (sc == NULL) return CHOOSE_NOT_STARTED;
        if (sc->isEnding) return CHOOSE_AT_ENDING;
        ChoiceNode* c = sc->getChoiceByPosition(position);
        if (c == NULL) return CHOOSE_BAD_NUMBER;
        if (!choiceIsAvailable(c, state)) return CHOOSE_LOCKED;
        if (graph->findScene(c->destSceneID) == NULL) return CHOOSE_BROKEN_LINK;

        history.push(currentSceneID, c->choiceID, state);   // 1. snapshot BEFORE
        applyEffects(c, state);                              // 2. change the state
        currentSceneID = c->destSceneID;                     // 3. move
        return CHOOSE_OK;
    }

    // UNDO: pop one record; put back BOTH the scene and the whole state.
    bool undo() {
        int sceneBefore, choiceID;
        StoryState stateBefore;
        if (!history.pop(sceneBefore, choiceID, stateBefore)) return false;
        currentSceneID = sceneBefore;
        state = stateBefore;
        return true;
    }

    // REWIND: keep only the first `keep` decisions (0 = back to the very start).
    bool rewindTo(int keep) {
        if (!started || keep < 0 || keep > history.size()) return false;
        while (history.size() > keep) undo();
        return true;
    }

    void showHistory() const {
        cout << "\nDecision history (oldest first):\n";
        history.printHistory(*graph);
    }
};

// ============================================================================
// 12. STORY ANALYZER  (ANALYZER MODE - independent of normal gameplay)
// ============================================================================
struct ValidationReport {
    int missingStart;
    int brokenLinks;
    int structuralDeadEnds;
    int endingsWithChoices;
    ValidationReport() : missingStart(0), brokenLinks(0), structuralDeadEnds(0), endingsWithChoices(0) {}
};

struct StateReport {
    int sceneCount;
    int unreachableByState;           // never reached with any reachable state
    int reachableOnPaperOnly;         // linked in the graph but conditions never satisfiable
    int deadEndScenes;                // reachable states with no available choice
    int statesVisited;
    StateReport() : sceneCount(0), unreachableByState(0), reachableOnPaperOnly(0),
                    deadEndScenes(0), statesVisited(0) {}
};

// Everything one state-aware DFS needs to remember.
struct ExploreContext {
    StateSet visited;                 // (scene,state) pairs already expanded
    bool* sceneSeen;                  // optional: which scenes were reached
    bool* sceneDeadEnd;               // optional: scenes with a dead-end state
    unsigned int endingMask;          // bit i set => ending i reachable
    int statesVisited;
    ExploreContext() : sceneSeen(NULL), sceneDeadEnd(NULL), endingMask(0), statesVisited(0) {}
};

struct PathContext {
    int pathScenes[MAX_PATH_DEPTH + 2];
    StoryState pathStates[MAX_PATH_DEPTH + 2];
    int pathChoices[MAX_PATH_DEPTH + 2];
    int depth;
    int maxDepth;
    int pathsFound;
    int pathsPrinted;
    int depthCutoffs;
    int loopsSkipped;
    int nodesVisited;
    bool aborted;
    PathContext() : depth(0), maxDepth(8), pathsFound(0), pathsPrinted(0),
                    depthCutoffs(0), loopsSkipped(0), nodesVisited(0), aborted(false) {}
};

struct TreeContext {
    int pathScenes[MAX_PATH_DEPTH + 2];
    StoryState pathStates[MAX_PATH_DEPTH + 2];
    int lines;
    bool aborted;
    TreeContext() : lines(0), aborted(false) {}
};

class StoryAnalyzer {
private:
    const StoryGraph* g;              // borrowed (read-only)
    unsigned int* endingBit;          // per scene index: its bit, or 0 if not an ending
    int* endingSceneIdx;              // ending number -> scene index
    int endingCount;

    StoryAnalyzer(const StoryAnalyzer&);
    StoryAnalyzer& operator=(const StoryAnalyzer&);

    static void indent(int spaces) { for (int i = 0; i < spaces; i++) cout << ' '; }

    // ---------------------------------------------------------------
    // STRUCTURAL DFS: marks every scene reachable by following edges
    // (ignores conditions).
    // ---------------------------------------------------------------
    void markReachable(int idx, bool* seen) const {
        seen[idx] = true;
        for (ChoiceNode* c = g->sceneAt(idx)->choiceHead; c != NULL; c = c->next) {
            int j = g->findSceneIndex(c->destSceneID);
            if (j >= 0 && !seen[j]) markReachable(j, seen);
        }
    }

    // ---------------------------------------------------------------
    // 3-COLOUR DFS for loop detection.
    //   0 WHITE = never visited
    //   1 GRAY  = on the CURRENT recursion path (still being explored)
    //   2 BLACK = completely finished
    // An edge to a GRAY scene closes a loop.  An edge to a BLACK scene is only
    // a merge (two branches meeting), NOT a loop.
    // ---------------------------------------------------------------
    void cycleDFS(int idx, int* color, int* path, int depth, int& cycles, bool verbose) const {
        color[idx] = 1;
        path[depth] = idx;
        for (ChoiceNode* c = g->sceneAt(idx)->choiceHead; c != NULL; c = c->next) {
            int j = g->findSceneIndex(c->destSceneID);
            if (j < 0) continue;
            if (color[j] == 1) {                       // back edge => loop
                cycles++;
                if (verbose) {
                    cout << "  Loop: ";
                    int pos = depth;
                    while (path[pos] != j) pos--;
                    for (int p = pos; p <= depth; p++)
                        cout << g->sceneAt(path[p])->sceneID << " -> ";
                    cout << g->sceneAt(j)->sceneID << "\n";
                }
            } else if (color[j] == 0) {
                cycleDFS(j, color, path, depth + 1, cycles, verbose);
            }
            // color[j] == 2 : merge, ignore
        }
        color[idx] = 2;
    }

    // ---------------------------------------------------------------
    // STATE-AWARE BACKTRACKING DFS (the heart of the analyzer).
    //   CHOOSE : saved = state;  applyEffects(choice, state);
    //   EXPLORE: recurse into the destination scene
    //   UNDO   : state = saved;   (one assignment restores EVERYTHING)
    // The visited set of (scene,state) pairs guarantees termination, even
    // when the story contains loops.
    // ---------------------------------------------------------------
    void exploreDFS(int sceneID, StoryState& state, ExploreContext& ctx) const {
        if (!ctx.visited.insert(sceneID, state)) return;   // seen this exact situation
        ctx.statesVisited++;
        int idx = g->findSceneIndex(sceneID);
        if (idx < 0) return;
        const Scene* sc = g->sceneAt(idx);
        if (ctx.sceneSeen != NULL) ctx.sceneSeen[idx] = true;
        if (sc->isEnding) { ctx.endingMask |= endingBit[idx]; return; }

        bool anyAvailable = false;
        for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next) {
            if (!choiceIsAvailable(c, state)) continue;
            if (g->findSceneIndex(c->destSceneID) < 0) continue;   // broken link
            anyAvailable = true;
            StoryState saved = state;                 // remember
            applyEffects(c, state);                   // CHOOSE
            exploreDFS(c->destSceneID, state, ctx);   // EXPLORE
            state = saved;                            // UNDO
        }
        if (!anyAvailable && ctx.sceneDeadEnd != NULL) ctx.sceneDeadEnd[idx] = true;
    }

    // ---------------------------------------------------------------
    // BFS core: returns the node of the nearest (scene,state) whose scene is
    // targetID, or NULL.  All nodes live in `pool` (caller frees it).
    // ---------------------------------------------------------------
    SearchNode* bfsToScene(int targetID, SearchNode*& pool, int& explored) const {
        explored = 0;
        if (g->findSceneIndex(g->getStartSceneID()) < 0) return NULL;
        StateSet visited;
        SearchQueue queue;
        StoryState initial;
        SearchNode* root = makeSearchNode(g->getStartSceneID(), initial, NULL, 0, 0, pool);
        visited.insert(root->sceneID, root->state);
        queue.enqueue(root);

        while (!queue.isEmpty()) {
            SearchNode* cur = queue.dequeue();
            explored++;
            if (cur->sceneID == targetID) return cur;
            const Scene* sc = g->findScene(cur->sceneID);
            if (sc == NULL || sc->isEnding) continue;
            for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next) {
                if (!choiceIsAvailable(c, cur->state)) continue;
                if (g->findSceneIndex(c->destSceneID) < 0) continue;
                StoryState next = cur->state;
                applyEffects(c, next);
                if (visited.insert(c->destSceneID, next)) {
                    SearchNode* node = makeSearchNode(c->destSceneID, next, cur,
                                                      c->choiceID, cur->depth + 1, pool);
                    queue.enqueue(node);
                }
            }
        }
        return NULL;
    }

    // Enumerates ALL reachable (scene,state) pairs (BFS). Returns false if the
    // state space exceeds `cap`.
    bool enumerateStates(SearchNode*& pool, StateSet& all, int cap) const {
        if (g->findSceneIndex(g->getStartSceneID()) < 0) return true;
        SearchQueue queue;
        StoryState initial;
        all.insert(g->getStartSceneID(), initial);
        queue.enqueue(makeSearchNode(g->getStartSceneID(), initial, NULL, 0, 0, pool));
        while (!queue.isEmpty()) {
            SearchNode* cur = queue.dequeue();
            const Scene* sc = g->findScene(cur->sceneID);
            if (sc == NULL || sc->isEnding) continue;
            for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next) {
                if (!choiceIsAvailable(c, cur->state)) continue;
                if (g->findSceneIndex(c->destSceneID) < 0) continue;
                StoryState next = cur->state;
                applyEffects(c, next);
                if (all.insert(c->destSceneID, next)) {
                    if (all.size() > cap) return false;
                    queue.enqueue(makeSearchNode(c->destSceneID, next, cur,
                                                 c->choiceID, cur->depth + 1, pool));
                }
            }
        }
        return true;
    }

    // ---------------------------------------------------------------
    // PATH ENUMERATION by backtracking (no global visited set: we want every
    // path, so only the CURRENT path is checked to stop endless loops).
    // ---------------------------------------------------------------
    void pathDFS(int sceneID, StoryState& state, PathContext& ctx) const {
        ctx.nodesVisited++;
        if (ctx.nodesVisited > MAX_PATH_NODES) { ctx.aborted = true; return; }
        ctx.pathScenes[ctx.depth] = sceneID;
        ctx.pathStates[ctx.depth] = state;
        const Scene* sc = g->findScene(sceneID);
        if (sc == NULL) return;

        if (sc->isEnding) {                       // a complete path
            ctx.pathsFound++;
            if (ctx.pathsPrinted < MAX_PATHS_TO_PRINT) {
                ctx.pathsPrinted++;
                cout << "  Path " << ctx.pathsPrinted << ": ";
                for (int i = 0; i < ctx.depth; i++)
                    cout << ctx.pathScenes[i] << " -[c" << ctx.pathChoices[i] << "]-> ";
                cout << ctx.pathScenes[ctx.depth] << "   => " << sc->endingName
                     << " (score " << state.score << ", " << ctx.depth << " choices)\n";
            }
            return;
        }
        if (ctx.depth >= ctx.maxDepth) { ctx.depthCutoffs++; return; }

        for (ChoiceNode* c = sc->choiceHead; c != NULL && !ctx.aborted; c = c->next) {
            if (!choiceIsAvailable(c, state)) continue;
            if (g->findSceneIndex(c->destSceneID) < 0) continue;
            StoryState saved = state;                 // remember
            applyEffects(c, state);                   // CHOOSE
            bool onPath = false;                      // same scene AND same state already on this path?
            for (int i = 0; i <= ctx.depth; i++)
                if (ctx.pathScenes[i] == c->destSceneID && ctx.pathStates[i].equals(state)) onPath = true;
            if (onPath) {
                ctx.loopsSkipped++;
            } else {
                ctx.pathChoices[ctx.depth] = c->choiceID;
                ctx.depth++;
                pathDFS(c->destSceneID, state, ctx);  // EXPLORE
                ctx.depth--;
            }
            state = saved;                            // UNDO
        }
    }

    // ---------------------------------------------------------------
    // DECISION TREE printer (also choose / explore / undo).
    // ---------------------------------------------------------------
    void treeDFS(int sceneID, StoryState& state, int depth, int maxDepth, TreeContext& ctx) const {
        if (ctx.lines >= MAX_TREE_LINES) { ctx.aborted = true; return; }
        ctx.pathScenes[depth] = sceneID;
        ctx.pathStates[depth] = state;
        const Scene* sc = g->findScene(sceneID);
        indent(depth * 4);
        if (sc == NULL) { cout << "[Scene " << sceneID << " MISSING]\n"; ctx.lines++; return; }
        cout << "[Scene " << sc->sceneID << "] " << sc->title;
        if (sc->isEnding) { cout << "   ** ENDING: " << sc->endingName << " **\n"; ctx.lines++; return; }
        cout << "\n";
        ctx.lines++;
        if (depth >= maxDepth) {
            indent(depth * 4 + 2); cout << "... (depth limit reached)\n"; ctx.lines++;
            return;
        }
        for (ChoiceNode* c = sc->choiceHead; c != NULL && !ctx.aborted; c = c->next) {
            indent(depth * 4 + 2);
            cout << "(c" << c->choiceID << ") " << c->text;
            if (!choiceIsAvailable(c, state)) {
                cout << "   [locked: " << lockedReasons(*g, c, state) << "]\n";
                ctx.lines++;
                continue;
            }
            if (g->findSceneIndex(c->destSceneID) < 0) {
                cout << "   [BROKEN LINK to scene " << c->destSceneID << "]\n";
                ctx.lines++;
                continue;
            }
            StoryState saved = state;                 // remember
            applyEffects(c, state);                   // CHOOSE
            bool onPath = false;
            for (int i = 0; i <= depth; i++)
                if (ctx.pathScenes[i] == c->destSceneID && ctx.pathStates[i].equals(state)) onPath = true;
            if (onPath) {
                cout << "   (loops back to scene " << c->destSceneID << ")\n";
                ctx.lines++;
            } else {
                cout << "\n";
                ctx.lines++;
                treeDFS(c->destSceneID, state, depth + 1, maxDepth, ctx);   // EXPLORE
            }
            state = saved;                            // UNDO
        }
    }

    void printEndingMask(unsigned int mask) const {
        bool any = false;
        for (int i = 0; i < endingCount; i++) {
            if (mask & (1u << i)) {
                const Scene* sc = g->sceneAt(endingSceneIdx[i]);
                cout << "    - [Scene " << sc->sceneID << "] " << sc->endingName << "\n";
                any = true;
            }
        }
        if (!any) cout << "    (none)\n";
    }

public:
    StoryAnalyzer(const StoryGraph* graph) : g(graph), endingCount(0) {
        int n = g->getSceneCount();
        endingBit = new unsigned int[n > 0 ? n : 1];
        endingSceneIdx = new int[MAX_ENDINGS];
        for (int i = 0; i < n; i++) {
            endingBit[i] = 0;
            if (g->sceneAt(i)->isEnding && endingCount < MAX_ENDINGS) {
                endingBit[i] = 1u << endingCount;
                endingSceneIdx[endingCount] = i;
                endingCount++;
            }
        }
    }
    ~StoryAnalyzer() { delete[] endingBit; delete[] endingSceneIdx; }

    // ------------------------------------------------------------------
    // 1. Structural validation (graph only, no state)
    // ------------------------------------------------------------------
    ValidationReport validateStructure(bool verbose) const {
        ValidationReport r;
        if (g->findSceneIndex(g->getStartSceneID()) < 0) {
            r.missingStart = 1;
            if (verbose) cout << "  ERROR: the start scene does not exist.\n";
        }
        for (int i = 0; i < g->getSceneCount(); i++) {
            const Scene* sc = g->sceneAt(i);
            if (sc->isEnding && sc->choiceCount > 0) {
                r.endingsWithChoices++;
                if (verbose) cout << "  WARNING: ending scene " << sc->sceneID
                                  << " has choices that can never be shown.\n";
            }
            if (!sc->isEnding && sc->choiceCount == 0) {
                r.structuralDeadEnds++;
                if (verbose) cout << "  WARNING: scene " << sc->sceneID << " (" << sc->title
                                  << ") is not an ending but has NO choices (dead end).\n";
            }
            for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next) {
                if (g->findSceneIndex(c->destSceneID) < 0) {
                    r.brokenLinks++;
                    if (verbose) cout << "  ERROR: choice c" << c->choiceID << " \"" << c->text
                                      << "\" in scene " << sc->sceneID
                                      << " points to missing scene " << c->destSceneID << ".\n";
                }
            }
        }
        return r;
    }

    // ------------------------------------------------------------------
    // 2. Unreachable scenes, tier 1: graph edges only, from the start scene
    // ------------------------------------------------------------------
    int structuralUnreachable(bool verbose) const {
        int n = g->getSceneCount();
        bool* seen = new bool[n > 0 ? n : 1];
        for (int i = 0; i < n; i++) seen[i] = false;
        int startIdx = g->findSceneIndex(g->getStartSceneID());
        if (startIdx >= 0) markReachable(startIdx, seen);
        int count = 0;
        for (int i = 0; i < n; i++) {
            if (!seen[i]) {
                count++;
                if (verbose) cout << "  Scene " << g->sceneAt(i)->sceneID << " ("
                                  << g->sceneAt(i)->title << ") can never be reached from the start.\n";
            }
        }
        delete[] seen;
        return count;
    }

    // ------------------------------------------------------------------
    // 3. Loops (structural), via the 3-colour DFS
    // ------------------------------------------------------------------
    int detectCycles(bool verbose) const {
        int n = g->getSceneCount();
        int startIdx = g->findSceneIndex(g->getStartSceneID());
        if (startIdx < 0) return 0;
        int* color = new int[n];
        int* path = new int[n + 1];
        for (int i = 0; i < n; i++) color[i] = 0;
        int cycles = 0;
        cycleDFS(startIdx, color, path, 0, cycles, verbose);
        delete[] color;
        delete[] path;
        return cycles;
    }

    // ------------------------------------------------------------------
    // 4. State-aware exploration from the start: unreachable-by-conditions
    //    scenes and dead-end states.
    // ------------------------------------------------------------------
    StateReport stateAwareReport(bool verbose) const {
        StateReport r;
        int n = g->getSceneCount();
        r.sceneCount = n;
        bool* seen = new bool[n > 0 ? n : 1];
        bool* dead = new bool[n > 0 ? n : 1];
        bool* structural = new bool[n > 0 ? n : 1];
        for (int i = 0; i < n; i++) seen[i] = dead[i] = structural[i] = false;

        int startIdx = g->findSceneIndex(g->getStartSceneID());
        if (startIdx >= 0) {
            markReachable(startIdx, structural);
            ExploreContext ctx;
            ctx.sceneSeen = seen;
            ctx.sceneDeadEnd = dead;
            StoryState initial;
            exploreDFS(g->getStartSceneID(), initial, ctx);
            r.statesVisited = ctx.statesVisited;
        }
        for (int i = 0; i < n; i++) {
            const Scene* sc = g->sceneAt(i);
            if (!seen[i]) {
                r.unreachableByState++;
                if (structural[i]) {
                    r.reachableOnPaperOnly++;
                    if (verbose) cout << "  Scene " << sc->sceneID << " (" << sc->title
                                      << "): linked in the graph, but NO sequence of choices can satisfy the conditions to enter it.\n";
                }
            }
            if (dead[i]) {
                r.deadEndScenes++;
                if (verbose) cout << "  Scene " << sc->sceneID << " (" << sc->title
                                  << "): the player can get STUCK here (no available choice in some reachable state).\n";
            }
        }
        delete[] seen; delete[] dead; delete[] structural;
        return r;
    }

    // ------------------------------------------------------------------
    // 5. Reachable endings from a scene, starting in a given state
    //    (takes the state by reference to prove backtracking restores it)
    // ------------------------------------------------------------------
    unsigned int reachableEndingMask(int sceneID, StoryState& state) const {
        ExploreContext ctx;
        exploreDFS(sceneID, state, ctx);
        return ctx.endingMask;
    }

    int reachableEndings(int sceneID, const StoryState& startState, bool verbose) const {
        StoryState working = startState;
        ExploreContext ctx;
        exploreDFS(sceneID, working, ctx);
        int reachable = 0;
        for (int i = 0; i < endingCount; i++) if (ctx.endingMask & (1u << i)) reachable++;
        if (verbose) {
            cout << "  Explored " << ctx.statesVisited << " distinct (scene, state) situations.\n";
            cout << "  Endings reachable from scene " << sceneID << ":\n";
            printEndingMask(ctx.endingMask);
            unsigned int all = 0;
            for (int i = 0; i < endingCount; i++) all |= (1u << i);
            unsigned int missing = all & ~ctx.endingMask;
            if (missing != 0) {
                cout << "  Endings NOT reachable from here:\n";
                printEndingMask(missing);
            }
        }
        return reachable;
    }

    // ------------------------------------------------------------------
    // 6. Shortest sequence of choices to a scene (BFS over scene+state)
    // ------------------------------------------------------------------
    int shortestPathChoices(int targetID, int* out, int maxCount) const {
        SearchNode* pool = NULL;
        int explored = 0;
        SearchNode* found = bfsToScene(targetID, pool, explored);
        int length = -1;
        if (found != NULL && found->depth <= maxCount) {
            length = found->depth;
            SearchNode* cur = found;
            for (int i = length - 1; i >= 0; i--) { out[i] = cur->viaChoiceID; cur = cur->parent; }
        }
        freeSearchPool(pool);
        return length;
    }

    int shortestLength(int targetID) const {
        SearchNode* pool = NULL;
        int explored = 0;
        SearchNode* found = bfsToScene(targetID, pool, explored);
        int length = (found == NULL) ? -1 : found->depth;
        freeSearchPool(pool);
        return length;
    }

    void printShortestPath(int targetID) const {
        const Scene* target = g->findScene(targetID);
        if (target == NULL) { cout << "  That scene does not exist.\n"; return; }
        SearchNode* pool = NULL;
        int explored = 0;
        SearchNode* found = bfsToScene(targetID, pool, explored);
        if (found == NULL) {
            cout << "  Scene " << targetID << " cannot be reached by any sequence of choices ("
                 << explored << " situations explored).\n";
            freeSearchPool(pool);
            return;
        }
        int length = found->depth;
        SearchNode** chain = new SearchNode*[length + 1];
        SearchNode* cur = found;
        for (int i = length; i >= 0; i--) { chain[i] = cur; cur = cur->parent; }

        cout << "  Shortest route to scene " << targetID << " (" << target->title << "): "
             << length << " choice(s).  BFS explored " << explored << " situations.\n\n";
        cout << "  Start: scene " << chain[0]->sceneID << "   "; printStateLine(*g, chain[0]->state);
        for (int i = 1; i <= length; i++) {
            const Scene* from = g->findScene(chain[i - 1]->sceneID);
            const ChoiceNode* c = from->getChoiceByID(chain[i]->viaChoiceID);
            cout << "  " << i << ". [" << from->sceneID << "] " << from->title
                 << "\n       choose (c" << c->choiceID << ") \"" << c->text << "\" -> scene " << c->destSceneID << "\n";
            cout << "       state: "; printStateLine(*g, chain[i]->state);
        }
        delete[] chain;
        freeSearchPool(pool);
    }

    // ------------------------------------------------------------------
    // 7. Ending-locking choices
    //    Definition: choice c, taken in situation (s, state), LOCKS ending E if
    //    E was reachable from (s, state) but is NOT reachable afterwards.
    //    Choices that lead straight into an ending are skipped (they trivially
    //    end the story).
    //    Returns the number of (choice, ending) pairs that lock.
    // ------------------------------------------------------------------
    int analyzeEndingLocks(bool verbose) const {
        SearchNode* pool = NULL;
        StateSet all;
        if (!enumerateStates(pool, all, MAX_STATES_FOR_LOCK_ANALYSIS)) {
            if (verbose) cout << "  State space is larger than " << MAX_STATES_FOR_LOCK_ANALYSIS
                              << " situations; analysis stopped (limitation of exhaustive search).\n";
            freeSearchPool(pool);
            return -1;
        }
        if (verbose) cout << "  Phase 1: " << all.size() << " reachable (scene, state) situations found.\n";

        // Phase 2: for every situation, which endings can still be reached?
        for (SearchNode* node = pool; node != NULL; node = node->poolNext) {
            StateNode* entry = all.find(node->sceneID, node->state);
            int idx = g->findSceneIndex(node->sceneID);
            if (g->sceneAt(idx)->isEnding) { entry->value = endingBit[idx]; continue; }
            StoryState tmp = node->state;
            entry->value = reachableEndingMask(node->sceneID, tmp);
        }
        if (verbose) cout << "  Phase 2: reachable-ending sets computed.\n";

        // Phase 3: compare before / after every available non-final choice.
        int rows = g->getMaxChoiceID() + 1;
        int cols = endingCount > 0 ? endingCount : 1;
        int* lockCount = new int[rows * cols];
        int* totalCount = new int[rows * cols];
        StoryState* example = new StoryState[rows * cols];
        for (int i = 0; i < rows * cols; i++) lockCount[i] = totalCount[i] = 0;

        for (SearchNode* node = pool; node != NULL; node = node->poolNext) {
            const Scene* sc = g->findScene(node->sceneID);
            if (sc->isEnding) continue;
            unsigned int before = all.find(node->sceneID, node->state)->value;
            for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next) {
                if (!choiceIsAvailable(c, node->state)) continue;
                const Scene* dest = g->findScene(c->destSceneID);
                if (dest == NULL || dest->isEnding) continue;       // final choice: skip
                StoryState after = node->state;
                applyEffects(c, after);
                unsigned int afterMask = all.find(c->destSceneID, after)->value;
                for (int e = 0; e < endingCount; e++) {
                    if (!(before & (1u << e))) continue;            // E was already impossible
                    int cell = c->choiceID * cols + e;
                    totalCount[cell]++;
                    if (!(afterMask & (1u << e))) {
                        if (lockCount[cell] == 0) example[cell] = node->state;
                        lockCount[cell]++;
                    }
                }
            }
        }

        int pairs = 0;
        for (int i = 0; i < g->getSceneCount(); i++) {
            const Scene* sc = g->sceneAt(i);
            for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next) {
                for (int e = 0; e < endingCount; e++) {
                    int cell = c->choiceID * cols + e;
                    if (lockCount[cell] == 0) continue;
                    pairs++;
                    if (verbose) {
                        const Scene* ending = g->sceneAt(endingSceneIdx[e]);
                        cout << "\n  Choice c" << c->choiceID << " \"" << c->text << "\" (scene " << sc->sceneID << ")\n";
                        cout << "    LOCKS ending \"" << ending->endingName << "\" in "
                             << lockCount[cell] << " of " << totalCount[cell]
                             << " situations where it is available and that ending is still reachable";
                        if (lockCount[cell] == totalCount[cell]) cout << "  (ALWAYS)";
                        cout << ".\n    Example state before choosing: ";
                        printStateLine(*g, example[cell]);
                    }
                }
            }
        }
        if (verbose && pairs == 0) cout << "\n  No choice permanently removes an ending.\n";
        delete[] lockCount; delete[] totalCount; delete[] example;
        freeSearchPool(pool);
        return pairs;
    }

    // ------------------------------------------------------------------
    // 8. Display decision paths / decision tree
    // ------------------------------------------------------------------
    void printDecisionPaths(int sceneID, const StoryState& startState, int maxDepth) const {
        if (g->findScene(sceneID) == NULL) { cout << "  That scene does not exist.\n"; return; }
        PathContext ctx;
        ctx.maxDepth = maxDepth;
        StoryState working = startState;
        pathDFS(sceneID, working, ctx);
        cout << "\n  Complete paths to an ending found: " << ctx.pathsFound
             << " (printed " << ctx.pathsPrinted << ", limit " << MAX_PATHS_TO_PRINT << ")\n";
        cout << "  Branches cut off by the depth limit (" << maxDepth << "): " << ctx.depthCutoffs << "\n";
        cout << "  Loop-backs skipped (same scene AND same state on the current path): " << ctx.loopsSkipped << "\n";
        if (ctx.aborted) cout << "  Search stopped at the work limit of " << MAX_PATH_NODES << " steps.\n";
    }

    void printDecisionTree(int sceneID, const StoryState& startState, int maxDepth) const {
        if (g->findScene(sceneID) == NULL) { cout << "  That scene does not exist.\n"; return; }
        TreeContext ctx;
        StoryState working = startState;
        cout << "\n";
        treeDFS(sceneID, working, 0, maxDepth, ctx);
        if (ctx.aborted) cout << "  ... output stopped after " << MAX_TREE_LINES << " lines.\n";
    }

    // ------------------------------------------------------------------
    // 9. Replay a sequence of choice IDs from the start of the story.
    //    Returns the final scene ID, or -1 if the sequence is invalid.
    // ------------------------------------------------------------------
    int replaySequence(const int* choiceIDs, int count, bool verbose) const {
        if (g->findSceneIndex(g->getStartSceneID()) < 0) return -1;
        StoryState state;
        int sceneID = g->getStartSceneID();
        if (verbose) { cout << "  Start at scene " << sceneID << "   "; printStateLine(*g, state); }
        for (int i = 0; i < count; i++) {
            const Scene* sc = g->findScene(sceneID);
            if (sc->isEnding) {
                if (verbose) cout << "  Step " << (i + 1) << ": the story already ended at scene " << sceneID << ".\n";
                return -1;
            }
            const ChoiceNode* c = sc->getChoiceByID(choiceIDs[i]);
            if (c == NULL) {
                if (verbose) cout << "  Step " << (i + 1) << ": choice c" << choiceIDs[i]
                                  << " does not exist in scene " << sceneID << ".\n";
                return -1;
            }
            if (!choiceIsAvailable(c, state)) {
                if (verbose) cout << "  Step " << (i + 1) << ": choice c" << c->choiceID
                                  << " is LOCKED in this state (" << lockedReasons(*g, c, state) << ").\n";
                return -1;
            }
            if (g->findSceneIndex(c->destSceneID) < 0) {
                if (verbose) cout << "  Step " << (i + 1) << ": broken link to scene " << c->destSceneID << ".\n";
                return -1;
            }
            StoryState before = state;
            applyEffects(c, state);
            sceneID = c->destSceneID;
            if (verbose) {
                cout << "  Step " << (i + 1) << ": [" << sc->sceneID << "] choose (c" << c->choiceID << ") \""
                     << c->text << "\" -> scene " << sceneID << "\n";
                if (c->effectCount > 0) {
                    cout << "      effects: ";
                    for (int k = 0; k < c->effectCount; k++)
                        cout << (k ? ", " : "") << describeEffect(*g, c->effects[k]);
                    cout << "\n";
                }
                cout << "      before: "; printStateLine(*g, before);
                cout << "      after:  "; printStateLine(*g, state);
            }
        }
        if (verbose) {
            const Scene* last = g->findScene(sceneID);
            cout << "  Finished in scene " << sceneID << " (" << last->title << ")";
            if (last->isEnding) cout << "  ** ENDING: " << last->endingName << " **";
            cout << "\n";
        }
        return sceneID;
    }
};

// ============================================================================
// 13. STORY CONTENT  (the only story-specific code in the project)
// ============================================================================
// Adding a new story means writing another function like these two; the
// engine above never needs to change.

enum { ITEM_KEY = 0, ITEM_JOURNAL = 1, ITEM_FLARE = 2 };
enum { FLAG_TRUSTED = 0, FLAG_DOOR_OPEN = 1, FLAG_KEEPER_SAVED = 2, FLAG_LAMP_FIXED = 3 };

void buildLighthouseStory(StoryGraph& g) {
    g.addItemName("Brass Key");
    g.addItemName("Keeper's Journal");
    g.addItemName("Signal Flare");
    g.addFlagName("Fisherman trusts you");
    g.addFlagName("Tower door open");
    g.addFlagName("Keeper rescued");
    g.addFlagName("Lamp repaired");

    g.addScene(1, "Blackwater Point",
        "The supply boat leaves you on a rain-lashed rock. The Blackwater lighthouse stands dark above you; "
        "no signal has come from it for two nights. The keeper's cottage is to your left, an old fisherman "
        "mends nets on the pier, and the tower door is straight ahead.", false);
    g.addScene(2, "The Keeper's Cottage",
        "A cold kitchen, a half-eaten meal, a bed that was never slept in. A drawer hangs open and a leather "
        "journal lies under the table.", false);
    g.addScene(3, "The Pier",
        "An old fisherman looks up from his nets and studies you. 'Nobody goes up there since the keeper "
        "vanished,' he mutters.", false);
    g.addScene(4, "The Fisherman's Tale",
        "The fisherman says only that he saw a light moving in the cellar window two nights ago, then turns "
        "back to his nets.", false);
    g.addScene(5, "The Lighthouse Door",
        "The tower door is locked fast and streaming with rain. A narrow window beside it is cracked.", false);
    g.addScene(6, "The Spiral Staircase",
        "Iron steps spiral up into the dark. Above you is the lamp room; below, a faint rattle of chains.", false);
    g.addScene(7, "The Lamp Room",
        "The great lamp is cold and dead. Its gear train is jammed with something, but you cannot tell what.", false);
    g.addScene(8, "The Cellar",
        "In your lantern light you find the keeper, alive, locked in an iron cage and too weak to speak. "
        "The cage has a brass lock.", false);
    g.addScene(9, "The Lamp Turns",
        "The gears catch. With a groan the lamp begins to turn, its beam sweeping the black water. Somewhere "
        "out at sea a ship's horn answers.", false);
    g.addScene(10, "Dawn at Blackwater",
        "You bring the keeper up to the lamp room and signal the mainland. By dawn a boat arrives, and the "
        "keeper names the saboteur. The beacon shines again.", true, "Beacon Restored");
    g.addScene(11, "A Long Night",
        "The lamp burns until sunrise, but you leave the point haunted by the rattle of chains below.",
        true, "Lone Vigil");
    g.addScene(12, "Onto the Rocks",
        "Without the beam, a supply ship misses the channel in the dark. You hear the hull split on the "
        "rocks and know it was your doing.", true, "Shipwreck");
    g.addScene(13, "Lost in the Dark",
        "You wrench at the cage until your lantern dies. The cellar is silent, and no one will think to "
        "look for you here.", true, "Lost in the Dark");
    g.addScene(14, "A Red Star at Sea",
        "Your flare tears a red scar across the sky. Fishing boats turn toward the point and find you "
        "before dawn, but the mystery of the keeper stays unsolved.", true, "Flare Rescue");
    g.setStart(1);

    // Alternative texts: earlier decisions change what a later scene says.
    g.setAltDescription(4,
        "Grateful for the shared meal, the fisherman lowers his voice: he saw a light in the cellar window "
        "two nights ago. Then he holds out an old signal flare. 'For when the lamp fails.'",
        COND_FLAG_SET, FLAG_TRUSTED, 0);
    g.setAltDescription(5,
        "The tower door stands open, rain blowing across the threshold. The way inside is clear.",
        COND_FLAG_SET, FLAG_DOOR_OPEN, 0);
    g.setAltDescription(7,
        "The great lamp is cold. The keeper's journal has a diagram of its gear train, and now you can see "
        "exactly where it was sabotaged.", COND_HAS_ITEM, ITEM_JOURNAL, 0);
    g.setAltDescription(8,
        "The cage hangs open. The keeper leans on you, weak but alive.", COND_FLAG_SET, FLAG_KEEPER_SAVED, 0);

    // Scene 1
    g.addChoice(1, "Search the keeper's cottage", 2);
    g.addChoice(1, "Talk to the old fisherman on the pier", 3);
    g.addChoice(1, "Go to the lighthouse door", 5);
    // Scene 2 (loops back to scene 1, items can only be taken once)
    g.addChoice(2, "Take the brass key from the kitchen drawer", 1)
        ->requireNoItem(ITEM_KEY)->giveItem(ITEM_KEY)->addScore(10);
    g.addChoice(2, "Read the keeper's journal", 1)
        ->requireNoItem(ITEM_JOURNAL)->giveItem(ITEM_JOURNAL)->addScore(5);
    g.addChoice(2, "Step back outside", 1);
    // Scene 3 (two different choices merge into scene 4)
    g.addChoice(3, "Share your food with him", 4)
        ->requireNoFlag(FLAG_TRUSTED)->setFlag(FLAG_TRUSTED)->addScore(10);
    g.addChoice(3, "Demand to know what he saw", 4)
        ->requireNoFlag(FLAG_TRUSTED)->addScore(-10);
    g.addChoice(3, "Ask him about the lighthouse again", 4)
        ->requireFlag(FLAG_TRUSTED);
    g.addChoice(3, "Walk back up the path", 1);
    // Scene 4
    g.addChoice(4, "Accept his old signal flare", 5)
        ->requireFlag(FLAG_TRUSTED)->requireNoItem(ITEM_FLARE)->giveItem(ITEM_FLARE)->addScore(5);
    g.addChoice(4, "Thank him and walk to the lighthouse", 5);
    // Scene 5 (merge point: scene 1 and scene 4 both lead here)
    g.addChoice(5, "Unlock the door with the brass key", 6)
        ->requireItem(ITEM_KEY)->requireNoFlag(FLAG_DOOR_OPEN)->setFlag(FLAG_DOOR_OPEN)->addScore(5);
    g.addChoice(5, "Break the window and climb in", 6)
        ->requireNoFlag(FLAG_DOOR_OPEN)->setFlag(FLAG_DOOR_OPEN)->addScore(-15);
    g.addChoice(5, "Go inside", 6)
        ->requireFlag(FLAG_DOOR_OPEN);
    g.addChoice(5, "Return to the shore", 1);
    // Scene 6
    g.addChoice(6, "Climb to the lamp room", 7);
    g.addChoice(6, "Follow the rattling chains down to the cellar", 8);
    g.addChoice(6, "Go back to the door", 5);
    // Scene 7
    g.addChoice(7, "Repair the lamp using the journal's diagram", 9)
        ->requireItem(ITEM_JOURNAL)->requireNoFlag(FLAG_LAMP_FIXED)->setFlag(FLAG_LAMP_FIXED)->addScore(20);
    g.addChoice(7, "Fire the signal flare out to sea", 14)
        ->requireItem(ITEM_FLARE)->removeItem(ITEM_FLARE)->addScore(10);
    g.addChoice(7, "Smash the jammed lamp in frustration", 12)
        ->addScore(-20);
    g.addChoice(7, "Go back down the stairs", 6);
    // Scene 8
    g.addChoice(8, "Open the cage with the brass key", 6)
        ->requireItem(ITEM_KEY)->requireNoFlag(FLAG_KEEPER_SAVED)->setFlag(FLAG_KEEPER_SAVED)->addScore(20);
    g.addChoice(8, "Pry at the cage with your bare hands", 13)
        ->requireNoItem(ITEM_KEY)->addScore(-10);
    g.addChoice(8, "Climb back to the stairs", 6);
    // Scene 9: the best ending needs a high score AND the keeper rescued
    g.addChoice(9, "Go down to search for the keeper", 6);
    g.addChoice(9, "Wait for dawn at the lamp", 11)
        ->requireNoFlag(FLAG_KEEPER_SAVED)->addScore(5);
    g.addChoice(9, "Bring the keeper up and signal the mainland", 10)
        ->requireFlag(FLAG_KEEPER_SAVED)->requireMinScore(60)->addScore(10);
    g.addChoice(9, "Rest with the keeper until dawn", 11)
        ->requireFlag(FLAG_KEEPER_SAVED)->requireMaxScore(59);
}

// A deliberately FAULTY story used to demonstrate the analyzer's error detection.
void buildTestStory(StoryGraph& g) {
    g.addItemName("Golden Idol");
    g.addFlagName("Bridge burned");

    g.addScene(1, "Riverside Camp", "You wake beside a roaring river. A rope bridge spans it.", false);
    g.addScene(2, "The Crossroads", "Three trails split here. A cliff edge drops away to one side.", false);
    g.addScene(3, "The Sealed Vault", "Treasure glitters behind a door that only opens for the Golden Idol.", false);
    g.addScene(4, "Safe Harbour", "You cross the bridge and find the road home.", true, "Home Safe");
    g.addScene(5, "The Forgotten Attic", "Nobody has linked to this room, ever.", false);
    g.addScene(6, "The Cliff Path", "The path ends abruptly. There is simply nothing more to do here.", false);
    g.addScene(7, "The Dark Woods", "Wolves circle in the dark.", true, "Eaten by Wolves");
    g.setStart(1);

    g.addChoice(1, "Walk to the crossroads", 2);
    g.addChoice(1, "Burn the rope bridge", 2)
        ->requireNoFlag(0)->setFlag(0);
    g.addChoice(1, "Enter the sealed vault", 3)
        ->requireItem(0);
    g.addChoice(2, "Cross the rope bridge", 4)
        ->requireNoFlag(0);
    g.addChoice(2, "Follow the trail into the woods", 7);
    g.addChoice(2, "Take the cliff path", 6);
    g.addChoice(2, "Crawl into the secret tunnel", 99);   // BROKEN LINK (scene 99 does not exist)
    g.addChoice(2, "Go back to camp", 1);
    g.addChoice(3, "Take the treasure", 4);
    g.addChoice(5, "Climb out of the attic", 4);
}

// ============================================================================
// 14. CONSOLE INPUT, MENUS, SELF-TESTS
// ============================================================================
class ConsoleInput {
public:
    static bool closed;               // set when input ends (Ctrl+D / Ctrl+Z / end of file)

    static string trim(const string& s) {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) b--;
        return s.substr(a, b - a);
    }

    static string readLine(const string& prompt) {
        cout << prompt;
        string line;
        if (!getline(cin, line)) { closed = true; return ""; }
        return trim(line);
    }

    // Accepts only an optional '-' and digits (no letters, no overflow).
    static bool parseInt(const string& s, int& out) {
        if (s.empty() || s.size() > 9) return false;
        size_t i = 0;
        bool negative = false;
        if (s[0] == '-') { negative = true; i = 1; if (s.size() == 1) return false; }
        int value = 0;
        for (; i < s.size(); i++) {
            if (s[i] < '0' || s[i] > '9') return false;
            value = value * 10 + (s[i] - '0');
        }
        out = negative ? -value : value;
        return true;
    }

    // Keeps asking until the number is in [minV, maxV]; false only if input closed.
    static bool readInt(const string& prompt, int minV, int maxV, int& out) {
        while (!closed) {
            string line = readLine(prompt);
            if (closed) return false;
            int v;
            if (parseInt(line, v) && v >= minV && v <= maxV) { out = v; return true; }
            cout << "  Please enter a whole number between " << minV << " and " << maxV << ".\n";
        }
        return false;
    }

    // Parses "3 7 12" into numbers. Returns the count, or -1 if invalid / too many.
    static int parseIntList(const string& line, int* out, int maxCount) {
        int count = 0;
        size_t i = 0;
        while (i < line.size()) {
            while (i < line.size() && (line[i] == ' ' || line[i] == ',' || line[i] == '\t')) i++;
            if (i >= line.size()) break;
            size_t j = i;
            while (j < line.size() && line[j] != ' ' && line[j] != ',' && line[j] != '\t') j++;
            int v;
            if (!parseInt(line.substr(i, j - i), v)) return -1;
            if (count >= maxCount) return -1;
            out[count++] = v;
            i = j;
        }
        return count;
    }
};
bool ConsoleInput::closed = false;

class Menu {
private:
    StoryGraph* graph;                // owned
    int storyNumber;
    StoryPlayer player;

    Menu(const Menu&);
    Menu& operator=(const Menu&);

    void loadStory(int number) {
        player.attach(NULL);          // the player must forget the old graph first
        delete graph;
        graph = new StoryGraph();
        if (number == 1) buildLighthouseStory(*graph);
        else buildTestStory(*graph);
        storyNumber = number;
        player.attach(graph);
    }

    void pause() {
        ConsoleInput::readLine("\n(press Enter to continue) ");
    }

    // ------------------------------ story information ---------------------
    void showStoryInfo() {
        cout << "\n--- STORY INFORMATION: "
             << (storyNumber == 1 ? "The Lighthouse at Blackwater Point" : "Faulty Test Story") << " ---\n";
        cout << " Scenes: " << graph->getSceneCount() << "   Choices: " << graph->countChoices()
             << "   Endings: " << graph->countEndings() << "   Start scene: " << graph->getStartSceneID() << "\n";
        cout << " Items: ";
        for (int i = 0; i < graph->getItemNameCount(); i++) cout << (i ? ", " : "") << graph->itemName(i);
        cout << "\n Flags: ";
        for (int i = 0; i < graph->getFlagNameCount(); i++) cout << (i ? ", " : "") << graph->flagName(i);
        cout << "\n\n Scenes, choice IDs and rules (used for replay):\n";
        for (int i = 0; i < graph->getSceneCount(); i++) {
            const Scene* sc = graph->sceneAt(i);
            cout << "  [" << sc->sceneID << "] " << sc->title;
            if (sc->isEnding) cout << "   ** ENDING: " << sc->endingName << " **";
            cout << "\n";
            for (ChoiceNode* c = sc->choiceHead; c != NULL; c = c->next) {
                cout << "      c" << c->choiceID << " -> [" << c->destSceneID << "] " << c->text;
                for (int k = 0; k < c->conditionCount; k++)
                    cout << (k == 0 ? "   {if " : "; ") << describeCondition(*graph, c->conditions[k])
                         << (k == c->conditionCount - 1 ? "}" : "");
                for (int k = 0; k < c->effectCount; k++)
                    cout << (k == 0 ? "   <" : ", ") << describeEffect(*graph, c->effects[k])
                         << (k == c->effectCount - 1 ? ">" : "");
                cout << "\n";
            }
        }
    }

    // ------------------------------ PLAY MODE -----------------------------
    void playMode(bool continueSession) {
        if (!continueSession || !player.isStarted()) {
            if (!player.start()) { cout << "This story has no valid start scene.\n"; return; }
        }
        bool redraw = true;
        while (!ConsoleInput::closed) {
            if (redraw) player.showScene();
            redraw = true;
            if (player.atEnding())
                cout << "\n Commands: u = undo   r = rewind   h = history   q = back to menu\n";
            else
                cout << "\n Enter a choice number.  u = undo   r = rewind   h = history   s = status   q = menu\n";
            string input = ConsoleInput::readLine("> ");
            if (ConsoleInput::closed) return;
            if (input == "q" || input == "Q") return;
            if (input == "u" || input == "U") {
                if (player.undo()) cout << "\n  Undone. State restored to before your last decision.\n";
                else { cout << "\n  Nothing to undo.\n"; redraw = false; }
            } else if (input == "h" || input == "H") {
                player.showHistory();
                redraw = false;
            } else if (input == "s" || input == "S") {
                cout << "\n "; printStateLine(*graph, player.getState());
                redraw = false;
            } else if (input == "r" || input == "R") {
                if (player.stepsTaken() == 0) { cout << "\n  You are already at the beginning.\n"; redraw = false; continue; }
                player.showHistory();
                int keep;
                cout << "  Rewind to which step? (0 = very start, " << player.stepsTaken()
                     << " = stay where you are)\n";
                if (!ConsoleInput::readInt("  keep first N decisions: ", 0, player.stepsTaken(), keep)) return;
                player.rewindTo(keep);
                cout << "\n  Rewound. Only the first " << keep << " decision(s) remain.\n";
            } else {
                int number;
                if (!ConsoleInput::parseInt(input, number)) {
                    cout << "\n  Unknown command. Type a choice number, or u / r / h / s / q.\n";
                    redraw = false;
                    continue;
                }
                int result = player.choose(number);
                if (result == CHOOSE_BAD_NUMBER) { cout << "\n  There is no choice number " << number << ".\n"; redraw = false; }
                else if (result == CHOOSE_LOCKED) { cout << "\n  That choice is locked right now - see the reason next to it.\n"; redraw = false; }
                else if (result == CHOOSE_BROKEN_LINK) { cout << "\n  Story data error: that choice leads to a scene that does not exist.\n"; redraw = false; }
                else if (result == CHOOSE_AT_ENDING) { cout << "\n  The story is over. Use u (undo) or r (rewind), or q to leave.\n"; redraw = false; }
            }
        }
    }

    // ------------------------------ ANALYZER MODE -------------------------
    // Asks for a scene ID that exists. Returns false if cancelled / input closed.
    bool askSceneID(const string& prompt, int& out) {
        int id;
        if (!ConsoleInput::readInt(prompt, -999999, 999999, id)) return false;
        if (graph->findScene(id) == NULL) { cout << "  There is no scene " << id << ".\n"; return false; }
        out = id;
        return true;
    }

    // Choose the state that analysis starts from.
    StoryState askStartState() {
        StoryState s;
        if (player.isStarted()) {
            string a = ConsoleInput::readLine("  Start from (1) an EMPTY state or (2) your CURRENT play state? [1/2]: ");
            if (a == "2") s = player.getState();
        }
        return s;
    }

    void analyzerMenu() {
        StoryAnalyzer analyzer(graph);
        while (!ConsoleInput::closed) {
            cout << "\n===== STORY ANALYZER =====\n"
                 << " 1. Full validation report (broken links, dead ends, unreachable scenes, loops)\n"
                 << " 2. Reachable endings from a scene\n"
                 << " 3. Shortest sequence of choices to a scene / ending\n"
                 << " 4. Ending-locking choices\n"
                 << " 5. Display decision paths (all routes to endings, depth limited)\n"
                 << " 6. Display decision tree for a section of the story\n"
                 << " 7. Replay a sequence of choice IDs\n"
                 << " 8. Replay the choices of my last play session\n"
                 << " 0. Back\n";
            int option;
            if (!ConsoleInput::readInt("Select: ", 0, 8, option)) return;
            if (option == 0) return;
            cout << "\n";
            if (option == 1) {
                cout << "--- Structure ---\n";
                ValidationReport v = analyzer.validateStructure(true);
                if (v.brokenLinks + v.missingStart + v.structuralDeadEnds + v.endingsWithChoices == 0)
                    cout << "  No structural problems.\n";
                cout << "--- Unreachable scenes (graph edges only) ---\n";
                if (analyzer.structuralUnreachable(true) == 0) cout << "  Every scene is linked from the start.\n";
                cout << "--- Unreachable scenes / stuck players (conditions and state taken into account) ---\n";
                StateReport sr = analyzer.stateAwareReport(true);
                if (sr.unreachableByState == 0 && sr.deadEndScenes == 0)
                    cout << "  Every scene can really be reached and nobody gets stuck.\n";
                cout << "  (" << sr.statesVisited << " distinct (scene, state) situations explored)\n";
                cout << "--- Loops (a loop is not always a bug: hubs you can return to are normal) ---\n";
                if (analyzer.detectCycles(true) == 0) cout << "  No loops.\n";
                pause();
            } else if (option == 2) {
                int id;
                if (!askSceneID("  Scene ID to start from: ", id)) continue;
                StoryState s = askStartState();
                analyzer.reachableEndings(id, s, true);
                pause();
            } else if (option == 3) {
                cout << "  Tip: ending scenes are marked in Story Information.\n";
                int id;
                if (!askSceneID("  Target scene ID: ", id)) continue;
                analyzer.printShortestPath(id);
                pause();
            } else if (option == 4) {
                cout << "  Exploring every reachable situation (this can take a moment)...\n";
                analyzer.analyzeEndingLocks(true);
                pause();
            } else if (option == 5) {
                int id, depth;
                if (!askSceneID("  Scene ID to start from: ", id)) continue;
                if (!ConsoleInput::readInt("  Maximum number of choices per path (1-" + intToString(MAX_PATH_DEPTH) + "): ",
                                           1, MAX_PATH_DEPTH, depth)) return;
                StoryState s = askStartState();
                analyzer.printDecisionPaths(id, s, depth);
                pause();
            } else if (option == 6) {
                int id, depth;
                if (!askSceneID("  Scene ID to start from: ", id)) continue;
                if (!ConsoleInput::readInt("  Depth (1-6): ", 1, 6, depth)) return;
                StoryState s = askStartState();
                analyzer.printDecisionTree(id, s, depth);
                pause();
            } else if (option == 7) {
                int ids[MAX_REPLAY_LENGTH];
                string line = ConsoleInput::readLine("  Enter choice IDs separated by spaces (see Story Information): ");
                if (ConsoleInput::closed) return;
                int n = ConsoleInput::parseIntList(line, ids, MAX_REPLAY_LENGTH);
                if (n < 0) { cout << "  Invalid list. Use only whole numbers separated by spaces.\n"; continue; }
                if (n == 0) { cout << "  Nothing to replay.\n"; continue; }
                cout << "\n";
                analyzer.replaySequence(ids, n, true);
                pause();
            } else if (option == 8) {
                if (!player.isStarted() || player.stepsTaken() == 0) {
                    cout << "  There is no play session with decisions to replay yet.\n";
                    continue;
                }
                int ids[MAX_REPLAY_LENGTH];
                int n = player.getHistory().copyChoicesOldestFirst(ids, MAX_REPLAY_LENGTH);
                if (n < 0) { cout << "  Session too long to replay.\n"; continue; }
                analyzer.replaySequence(ids, n, true);
                pause();
            }
        }
    }

public:
    Menu() : graph(NULL), storyNumber(1), player(NULL) { loadStory(1); }
    ~Menu() { player.attach(NULL); delete graph; }

    void run() {
        cout << "\n##############################################\n"
             << "#      INTERACTIVE STORY PATH EXPLORER       #\n"
             << "##############################################\n";
        while (!ConsoleInput::closed) {
            cout << "\n===== MAIN MENU =====   (story: "
                 << (storyNumber == 1 ? "Lighthouse" : "Faulty Test Story") << ")\n"
                 << " 1. Choose story\n"
                 << " 2. PLAY: start a new story\n"
                 << " 3. PLAY: continue current story" << (player.isStarted() ? "" : "   (no session yet)") << "\n"
                 << " 4. ANALYZER\n"
                 << " 5. Story information\n"
                 << " 6. Run built-in self-tests\n"
                 << " 0. Exit\n";
            int option;
            if (!ConsoleInput::readInt("Select: ", 0, 6, option)) break;
            if (option == 0) break;
            if (option == 1) {
                cout << " 1) The Lighthouse at Blackwater Point (main story)\n"
                     << " 2) Faulty Test Story (has deliberate bugs for the analyzer to find)\n";
                int which;
                if (!ConsoleInput::readInt("Story: ", 1, 2, which)) break;
                loadStory(which);
                cout << " Story loaded.\n";
            } else if (option == 2) playMode(false);
            else if (option == 3) {
                if (!player.isStarted()) cout << "\n No session yet - choose 'start a new story'.\n";
                else playMode(true);
            } else if (option == 4) analyzerMenu();
            else if (option == 5) { showStoryInfo(); pause(); }
            else if (option == 6) {
                extern int runSelfTests();
                runSelfTests();
                pause();
            }
        }
        cout << "\nGoodbye!\n";
    }
};

// ----------------------------------------------------------------------------
// SELF-TESTS: automatic checks of the tricky parts (state restoration, undo,
// rewind, BFS, loops, ending locks, broken data, invalid input).
// ----------------------------------------------------------------------------
class TestRunner {
public:
    int passed, failed;
    TestRunner() : passed(0), failed(0) {}
    void check(const string& name, bool ok) {
        cout << "  [" << (ok ? "PASS" : "FAIL") << "] " << name << "\n";
        if (ok) passed++; else failed++;
    }
};

int runSelfTests() {
    TestRunner t;
    cout << "\n===== SELF-TESTS =====\n";

    StoryGraph lh;
    buildLighthouseStory(lh);

    // --- Play mode: undo / rewind / locked choices -------------------------
    cout << "\n-- Play mode (undo, rewind, validation) --\n";
    {
        StoryPlayer p(&lh);
        t.check("start() succeeds and puts the player in scene 1", p.start() && p.getCurrentSceneID() == 1);
        StoryState fresh;
        p.choose(1);                                     // -> cottage (2)
        p.choose(1);                                     // take key (+10) -> scene 1
        t.check("taking the key gives item and 10 points",
                p.getState().items[ITEM_KEY] && p.getState().score == 10 && p.getCurrentSceneID() == 1);
        p.undo();
        t.check("undo restores scene 2 AND removes key and score",
                p.getCurrentSceneID() == 2 && !p.getState().items[ITEM_KEY] && p.getState().score == 0);
        p.undo();
        t.check("second undo returns to scene 1 with the original state",
                p.getCurrentSceneID() == 1 && p.getState().equals(fresh) && p.stepsTaken() == 0);
        t.check("undo on an empty history is refused", !p.undo());
    }
    {
        StoryPlayer p(&lh);
        p.start();
        p.choose(1); p.choose(1); p.choose(1); p.choose(2);   // cottage, key, cottage, journal
        t.check("four decisions recorded", p.stepsTaken() == 4);
        StoryState afterKey;
        p.rewindTo(2);
        t.check("rewind to step 2: scene 1, has key, no journal",
                p.getCurrentSceneID() == 1 && p.getState().items[ITEM_KEY] && !p.getState().items[ITEM_JOURNAL]
                && p.getState().score == 10 && p.stepsTaken() == 2);
        p.rewindTo(0);
        StoryState fresh;
        t.check("rewind to 0 restores the initial state", p.getCurrentSceneID() == 1 && p.getState().equals(fresh));
        t.check("rewind beyond history is refused", !p.rewindTo(5) && !p.rewindTo(-1));
    }
    {
        StoryPlayer p(&lh);
        p.start();
        p.choose(3);                                     // door (scene 5), no key
        t.check("locked choice (needs key) is rejected", p.choose(1) == CHOOSE_LOCKED && p.getCurrentSceneID() == 5);
        t.check("rejected choice leaves history untouched", p.stepsTaken() == 1);
        t.check("invalid choice numbers are rejected", p.choose(0) == CHOOSE_BAD_NUMBER && p.choose(99) == CHOOSE_BAD_NUMBER);
        p.choose(2);                                     // break window -> 6, flag set
        t.check("breaking the window sets the door flag", p.getState().flags[FLAG_DOOR_OPEN] && p.getCurrentSceneID() == 6);
    }
    {
        StoryPlayer p(&lh);
        p.start();
        p.choose(3); p.choose(2); p.choose(1);           // door, window, up to lamp room (7)
        p.choose(3);                                     // smash lamp -> shipwreck (12)
        t.check("ending reached (Shipwreck) and further choices refused",
                p.atEnding() && p.choose(1) == CHOOSE_AT_ENDING);
        p.undo();
        t.check("undo works from an ending", !p.atEnding() && p.getCurrentSceneID() == 7);
    }

    // --- Analyzer on the main story -------------------------------------
    cout << "\n-- Analyzer on the Lighthouse story --\n";
    StoryAnalyzer a(&lh);
    ValidationReport v = a.validateStructure(false);
    t.check("no broken links / dead ends / missing start",
            v.brokenLinks == 0 && v.structuralDeadEnds == 0 && v.missingStart == 0 && v.endingsWithChoices == 0);
    t.check("every scene reachable from the start (graph)", a.structuralUnreachable(false) == 0);
    StateReport sr = a.stateAwareReport(false);
    t.check("every scene reachable when conditions are respected", sr.unreachableByState == 0);
    t.check("no player can get stuck", sr.deadEndScenes == 0);
    t.check("loops are detected (story has hub loops)", a.detectCycles(false) > 0);
    StoryState empty;
    t.check("all 5 endings are reachable from the start", a.reachableEndings(1, empty, false) == 5);

    // Backtracking must restore the state it was given.
    StoryState withKey;
    withKey.items[ITEM_KEY] = true;
    withKey.score = 30;
    StoryState copyOfKey = withKey;
    a.reachableEndingMask(1, withKey);
    t.check("backtracking leaves the caller's state unchanged (no leakage)", withKey.equals(copyOfKey));

    // Same scene, different state => different reachable endings (no leakage).
    unsigned int maskNoKeyCellar;
    {
        // Scene 6 in a state where the door route is closed off: still all reachable via loops,
        // so instead compare the two extreme situations at scene 9 (lamp repaired).
        StoryState repairedLowScore;                       // lamp fixed, keeper NOT saved, no key
        repairedLowScore.flags[FLAG_LAMP_FIXED] = true;
        StoryState repairedKeeperSaved;                    // keeper saved, score high
        repairedKeeperSaved.flags[FLAG_LAMP_FIXED] = true;
        repairedKeeperSaved.flags[FLAG_KEEPER_SAVED] = true;
        repairedKeeperSaved.score = 80;
        maskNoKeyCellar = a.reachableEndingMask(9, repairedLowScore);
        unsigned int maskSaved = a.reachableEndingMask(9, repairedKeeperSaved);
        t.check("different states at the same scene give different results", maskNoKeyCellar != maskSaved);
    }

    t.check("shortest route to 'Shipwreck' (scene 12) is 4 choices", a.shortestLength(12) == 4);
    t.check("shortest route to 'Lost in the Dark' (scene 13) is 4 choices", a.shortestLength(13) == 4);
    t.check("shortest route to 'Flare Rescue' (scene 14) is 6 choices", a.shortestLength(14) == 6);
    t.check("shortest route to 'Lone Vigil' (scene 11) is 7 choices", a.shortestLength(11) == 7);
    t.check("shortest route to 'Beacon Restored' (scene 10) is 11 choices", a.shortestLength(10) == 11);
    t.check("unknown scene gives no route", a.shortestLength(777) == -1);

    int route[MAX_REPLAY_LENGTH];
    int routeLen = a.shortestPathChoices(10, route, MAX_REPLAY_LENGTH);
    t.check("replaying the BFS route reaches the same ending",
            routeLen == 11 && a.replaySequence(route, routeLen, false) == 10);
    int badRoute[1] = { 9999 };
    t.check("replay rejects a choice that does not exist", a.replaySequence(badRoute, 1, false) == -1);
    int lockedRoute[2] = { 3, 13 };                       // c3 = go to door; c13 = unlock (needs key)
    t.check("replay rejects a locked choice", a.replaySequence(lockedRoute, 2, false) == -1);

    int locks = a.analyzeEndingLocks(false);
    t.check("ending-lock analysis finds the window/score lock", locks >= 1);

    // --- Analyzer on the faulty story ------------------------------------
    cout << "\n-- Analyzer on the Faulty Test Story --\n";
    StoryGraph bad;
    buildTestStory(bad);
    StoryAnalyzer b(&bad);
    ValidationReport bv = b.validateStructure(false);
    t.check("finds the broken link to scene 99", bv.brokenLinks == 1);
    t.check("finds the structural dead end (scene 6)", bv.structuralDeadEnds == 1);
    t.check("finds exactly one unlinked scene (scene 5)", b.structuralUnreachable(false) == 1);
    StateReport bs = b.stateAwareReport(false);
    t.check("finds scene 3 (vault) is linked but impossible to enter", bs.reachableOnPaperOnly == 1);
    t.check("scenes 3 and 5 are both unreachable by state", bs.unreachableByState == 2);
    t.check("finds the stuck player in scene 6", bs.deadEndScenes == 1);
    t.check("finds loops (camp <-> crossroads)", b.detectCycles(false) >= 1);
    t.check("burning the bridge is reported as an ending-locking choice", b.analyzeEndingLocks(false) == 1);
    t.check("shortest route to 'Home Safe' is 2 choices", b.shortestLength(4) == 2);
    t.check("orphan scene 5 has no route", b.shortestLength(5) == -1);
    StoryPlayer bp(&bad);
    bp.start();
    bp.choose(1);                                         // -> crossroads
    t.check("play mode refuses a broken link safely", bp.choose(4) == CHOOSE_BROKEN_LINK && bp.getCurrentSceneID() == 2);

    // --- Data structure unit checks --------------------------------------
    cout << "\n-- Data structures --\n";
    {
        HistoryStack st;
        StoryState s1, s2;
        s2.score = 7;
        t.check("new stack is empty", st.isEmpty() && st.peek() == NULL);
        st.push(1, 10, s1);
        st.push(2, 20, s2);
        t.check("peek shows the last pushed item", st.peek()->choiceID == 20 && st.size() == 2);
        int sc, ch; StoryState out;
        st.pop(sc, ch, out);
        t.check("pop returns items in LIFO order with their state", sc == 2 && ch == 20 && out.score == 7);
        st.pop(sc, ch, out);
        t.check("stack empty again; extra pop is refused", st.isEmpty() && !st.pop(sc, ch, out));
    }
    {
        SearchQueue q;
        SearchNode n1, n2;
        n1.sceneID = 1; n2.sceneID = 2;
        q.enqueue(&n1); q.enqueue(&n2);
        t.check("queue returns items in FIFO order", q.dequeue()->sceneID == 1 && q.dequeue()->sceneID == 2);
        t.check("empty queue returns NULL", q.isEmpty() && q.dequeue() == NULL);
    }
    {
        StateSet set;
        StoryState x, y;
        y.score = 5;
        t.check("state set: first insert is new", set.insert(1, x));
        t.check("state set: duplicate insert is rejected", !set.insert(1, x));
        t.check("same scene with different state is a different entry", set.insert(1, y) && set.size() == 2);
        t.check("state set: contains works", set.contains(1, y) && !set.contains(2, y));
    }
    {
        StoryGraph empty;
        StoryAnalyzer e(&empty);
        t.check("empty story: analyzer does not crash", e.validateStructure(false).missingStart == 1
                && e.shortestLength(1) == -1 && e.detectCycles(false) == 0);
        StoryPlayer ep(&empty);
        t.check("empty story cannot be started", !ep.start());
    }
    {
        int numbers[5];
        t.check("input parsing accepts '3 7 12'", ConsoleInput::parseIntList("3 7 12", numbers, 5) == 3 && numbers[2] == 12);
        t.check("input parsing rejects letters", ConsoleInput::parseIntList("3 x", numbers, 5) == -1);
        int v2;
        t.check("parseInt rejects empty and text", !ConsoleInput::parseInt("", v2) && !ConsoleInput::parseInt("12ab", v2));
    }

    cout << "\n===== " << t.passed << " passed, " << t.failed << " failed =====\n";
    return t.failed;
}

// ============================================================================
int main(int argc, char* argv[]) {
    // "story --test" runs the self-tests without the menu (handy for checking a build).
    if (argc > 1 && string(argv[1]) == "--test") return runSelfTests() == 0 ? 0 : 1;
    Menu menu;
    menu.run();
    return 0;
}
