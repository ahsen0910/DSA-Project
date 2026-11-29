/*
 * ============================================================================
 *  INTERACTIVE STORY PATH EXPLORER   (Data Structures Lab Project)
 * ============================================================================
 *  HOW TO BUILD
 *    Windows (GUI, default):  g++ Story.cpp -o StoryGUI.exe -mwindows
 *                             (if you get a linker error add  -lgdi32)
 *    Console version:         g++ Story.cpp -o story -DCONSOLE
 *
 *  DATA STRUCTURES (all written by hand, no STL containers)
 *    StoryGraph    graph of scenes. Every scene has a linked list of choices
 *                  (this is called an "adjacency list").
 *    HistoryStack  linked-list STACK. Used for undo / rewind.
 *    SearchQueue   linked-list QUEUE. Used for BFS (shortest route).
 *    StateSet      HASH TABLE with chaining. Remembers "scene + state" pairs
 *                  that we already visited.
 *
 *  ALGORITHMS
 *    - recursive DFS with BACKTRACKING  (choose -> explore -> undo)
 *    - DFS with 3 colours to find loops
 *    - BFS to find the shortest route to a scene
 *
 *  MAIN IDEA
 *    The analyzer does not only look at scenes, it looks at
 *    (scene + player state). The same scene with a different score or a
 *    different key is a different situation.
 *    StoryState only has ints and arrays, so  "saved = state;"  copies
 *    everything and  "state = saved;"  restores everything.
 *
 *  OWNERSHIP (who deletes what)
 *    StoryGraph deletes its Scenes, a Scene deletes its choices,
 *    HistoryStack and StateSet delete their own nodes.
 *    The player and the analyzer only BORROW the graph (they never delete it).
 *    Classes that own memory have a private copy constructor, so nobody can
 *    copy them by mistake (that would cause a double delete).
 *
 *  The GUI at the bottom is a small game screen drawn by hand with the plain
 *  Win32 / GDI API (nothing extra to install). It only calls the same
 *  StoryPlayer and StoryAnalyzer as the console version.
 * ============================================================================
 */
#if defined(_WIN32) && !defined(CONSOLE)
#define GUI
#endif

#ifdef GUI
#include <windows.h>      // must come BEFORE "using namespace std"
#endif
#include <iostream>
#include <string>
#include <cmath>          // only used for drawing the stars in the GUI
using namespace std;


// ============================================================================
// 1. CONSTANTS AND PLAYER STATE
// ============================================================================
const int MAX_FLAGS = 8;
const int MAX_ITEMS = 8;
const int MAX_CONDITIONS = 3;      // max conditions on one choice
const int MAX_EFFECTS = 4;         // max effects on one choice
const int SCORE_MAX = 100;         // score stays between 0 and 100 (so the number of states is finite)
const int MAX_STATES = 6000;       // safety limit for the exhaustive search
const int HASH_BUCKETS = 1009;
const int MAX_ENDINGS = 30;
const int MAX_REPLAY = 200;

// kinds of conditions (a choice is only available if its conditions are true)
const int COND_ITEM = 0;           // player has the item
const int COND_NO_ITEM = 1;        // player does NOT have the item
const int COND_FLAG = 2;           // flag is set
const int COND_NO_FLAG = 3;        // flag is NOT set
const int COND_MIN_SCORE = 4;      // score >= value
const int COND_MAX_SCORE = 5;      // score <= value

// kinds of effects (what happens when a choice is taken)
const int EFF_SCORE = 0;           // add value to score
const int EFF_GIVE = 1;            // give an item
const int EFF_TAKE = 2;            // remove an item
const int EFF_SET = 3;             // set a flag

// results of StoryPlayer::choose()
const int CHOOSE_OK = 0;
const int CHOOSE_BAD_NUMBER = 1;
const int CHOOSE_LOCKED = 2;
const int CHOOSE_BROKEN_LINK = 3;
const int CHOOSE_AT_ENDING = 4;
const int CHOOSE_NOT_STARTED = 5;

// converts a number to text (so we do not need any extra library)
string intToString(int v) {
    if (v == 0) return "0";
    // work with a positive number and remember the sign
    bool negative = false;
    if (v < 0) { negative = true; v = -v; }
    string s = "";
    while (v > 0) {
        char digit = (char)('0' + v % 10);
        s = string(1, digit) + s;
        v = v / 10;
    }
    if (negative) s = "-" + s;
    return s;
}

// Everything the player carries. No pointers inside, so copying is safe.
struct StoryState {
    int score;
    bool flags[MAX_FLAGS];
    bool items[MAX_ITEMS];

    // a new state is always empty: score 0, no items, no flags
    StoryState() { reset(); }

    void reset() {
        score = 0;
        for (int i = 0; i < MAX_FLAGS; i++) flags[i] = false;
        for (int i = 0; i < MAX_ITEMS; i++) items[i] = false;
    }

    // two states are the same only if score, every flag and every item match
    bool equals(const StoryState& other) const {
        if (score != other.score) return false;
        for (int i = 0; i < MAX_FLAGS; i++)
            if (flags[i] != other.flags[i]) return false;
        for (int i = 0; i < MAX_ITEMS; i++)
            if (items[i] != other.items[i]) return false;
        return true;
    }

    // turns the whole state into one number (used by the hash table)
    unsigned int hashValue() const {
        unsigned int h = (unsigned int)score;
        for (int i = 0; i < MAX_FLAGS; i++) h = h * 3 + (flags[i] ? 1 : 0);
        for (int i = 0; i < MAX_ITEMS; i++) h = h * 3 + (items[i] ? 1 : 0);
        return h;
    }
};

// One Rule is used for BOTH conditions (COND_...) and effects (EFF_...).
struct Rule {
    int type;
    int index;      // which item / flag
    int value;      // score value
    Rule() : type(0), index(0), value(0) {}
};


// ============================================================================
// 2. CHOICES, SCENES AND THE STORY GRAPH
// ============================================================================

// One choice = one edge of the graph = one node of the scene's linked list.
struct ChoiceNode {
    int id;                          // unique number (used when replaying)
    string text;
    int dest;                        // ID of the scene this choice leads to
    Rule conds[MAX_CONDITIONS];
    int condCount;
    Rule effects[MAX_EFFECTS];
    int effectCount;
    ChoiceNode* next;                // next choice in the same scene

    // a new choice starts with no conditions, no effects and no next node
    ChoiceNode(int newId, const string& newText, int newDest) {
        id = newId;
        text = newText;
        dest = newDest;
        condCount = 0;
        effectCount = 0;
        next = NULL;
    }

    // The functions below return "this" so the story data can be written in one
    // line, e.g.  addChoice(...)->needItem(KEY)->addScore(10);
    ChoiceNode* addCondition(int type, int index, int value) {
        // put the condition in the next free slot
        if (condCount < MAX_CONDITIONS) {
            conds[condCount].type = type;
            conds[condCount].index = index;
            conds[condCount].value = value;
            condCount++;
        }
        else cerr << "story error: too many conditions on choice " << id << "\n";
        return this;
    }
    ChoiceNode* addEffect(int type, int index, int value) {
        // put the effect in the next free slot
        if (effectCount < MAX_EFFECTS) {
            effects[effectCount].type = type;
            effects[effectCount].index = index;
            effects[effectCount].value = value;
            effectCount++;
        }
        else cerr << "story error: too many effects on choice " << id << "\n";
        return this;
    }

    // short names to make the story data easy to read
    ChoiceNode* needItem(int i)   { return addCondition(COND_ITEM, i, 0); }
    ChoiceNode* needNoItem(int i) { return addCondition(COND_NO_ITEM, i, 0); }
    ChoiceNode* needFlag(int i)   { return addCondition(COND_FLAG, i, 0); }
    ChoiceNode* needNoFlag(int i) { return addCondition(COND_NO_FLAG, i, 0); }
    ChoiceNode* minScore(int v)   { return addCondition(COND_MIN_SCORE, 0, v); }
    ChoiceNode* maxScore(int v)   { return addCondition(COND_MAX_SCORE, 0, v); }
    ChoiceNode* addScore(int v)   { return addEffect(EFF_SCORE, 0, v); }
    ChoiceNode* giveItem(int i)   { return addEffect(EFF_GIVE, i, 0); }
    ChoiceNode* takeItem(int i)   { return addEffect(EFF_TAKE, i, 0); }
    ChoiceNode* setFlag(int i)    { return addEffect(EFF_SET, i, 0); }
};

// Is ONE condition true for this state?
bool conditionHolds(const Rule& c, const StoryState& s) {
    // look at the kind of condition and compare it with the player's state
    if (c.type == COND_ITEM)      return s.items[c.index];
    if (c.type == COND_NO_ITEM)   return !s.items[c.index];
    if (c.type == COND_FLAG)      return s.flags[c.index];
    if (c.type == COND_NO_FLAG)   return !s.flags[c.index];
    if (c.type == COND_MIN_SCORE) return s.score >= c.value;
    if (c.type == COND_MAX_SCORE) return s.score <= c.value;
    return false;
}

// A choice is available only if ALL its conditions are true.
bool isAvailable(const ChoiceNode* c, const StoryState& s) {
    for (int i = 0; i < c->condCount; i++) {
        if (!conditionHolds(c->conds[i], s)) return false;
    }
    return true;
}

// Changes the state like the choice says (this is the "CHOOSE" step).
void applyChoice(const ChoiceNode* c, StoryState& s) {
    for (int i = 0; i < c->effectCount; i++) {
        // apply the effects one by one
        const Rule& e = c->effects[i];
        // score: add the value, then keep it inside 0..SCORE_MAX (so the number of states stays finite)
        if (e.type == EFF_SCORE) {
            s.score = s.score + e.value;
            if (s.score > SCORE_MAX) s.score = SCORE_MAX;
            if (s.score < 0) s.score = 0;
        }
        // items and flags are just switched on or off
        else if (e.type == EFF_GIVE) s.items[e.index] = true;
        else if (e.type == EFF_TAKE) s.items[e.index] = false;
        else if (e.type == EFF_SET)  s.flags[e.index] = true;
    }
}

// A Scene is one vertex of the graph. It owns the linked list of its choices (its adjacency list).
class Scene {
private:
    Scene(const Scene&);                 // private = copying is not allowed
    Scene& operator=(const Scene&);
public:
    int id;
    string title;
    string text;
    bool hasAlt;                         // some scenes show a different text after earlier decisions
    string altText;
    Rule altCond;
    bool isEnding;
    string endingName;
    ChoiceNode* head;                    // first choice of the linked list
    int choiceCount;

    // an empty scene: no choices yet
    Scene(int newId, const string& newTitle, const string& newText, bool ending, const string& endName) {
        id = newId;
        title = newTitle;
        text = newText;
        hasAlt = false;
        isEnding = ending;
        endingName = endName;
        head = NULL;
        choiceCount = 0;
    }

    ~Scene() {                           // delete the whole linked list
        while (head != NULL) {
            ChoiceNode* nextNode = head->next;
            delete head;
            head = nextNode;
        }
    }

    // add a choice at the END of the list (so the order stays the same)
    ChoiceNode* append(ChoiceNode* node) {
        // empty list: the new node becomes the head
        if (head == NULL) {
            head = node;
        } else {
            // otherwise walk to the last node and link the new one after it
            ChoiceNode* temp = head;
            while (temp->next != NULL) temp = temp->next;
            temp->next = node;
        }
        choiceCount++;
        return node;
    }

    // position starts at 1 (like the menu numbers)
    ChoiceNode* choiceAt(int position) const {
        if (position < 1) return NULL;
        // walk (position - 1) steps down the list
        ChoiceNode* temp = head;
        for (int i = 1; temp != NULL && i < position; i++) temp = temp->next;
        return temp;
    }

    ChoiceNode* choiceByID(int choiceId) const {
        // linear search through the choices
        for (ChoiceNode* temp = head; temp != NULL; temp = temp->next) {
            if (temp->id == choiceId) return temp;
        }
        return NULL;
    }

    // normal text, or the alternative text if its condition is true
    const string& textFor(const StoryState& s) const {
        if (hasAlt && conditionHolds(altCond, s)) return altText;
        return text;
    }
};

// The directed graph: an array of Scene pointers. Every Scene holds a linked list of its outgoing choices.
class StoryGraph {
private:
    Scene** scenes;                      // dynamic array of Scene POINTERS
    int count;
    int capacity;
    int startID;
    int nextChoiceID;
    string itemNames[MAX_ITEMS];
    int itemCount;
    string flagNames[MAX_FLAGS];
    int flagCount;
    StoryGraph(const StoryGraph&);
    StoryGraph& operator=(const StoryGraph&);
public:
    // start with room for 8 scenes (the array doubles when it is full)
    StoryGraph() {
        count = 0;
        capacity = 8;
        startID = -1;
        nextChoiceID = 1;
        itemCount = 0;
        flagCount = 0;
        scenes = new Scene*[capacity];
    }
    // every scene deletes its own choices, so we only delete the scenes and then the array
    ~StoryGraph() {
        for (int i = 0; i < count; i++) delete scenes[i];
        delete[] scenes;
    }

    // returns the slot number of the new item (-1 if all MAX_ITEMS slots are used)
    int addItem(const string& name) {
        if (itemCount >= MAX_ITEMS) { cerr << "story error: too many items\n"; return -1; }
        itemNames[itemCount] = name;
        return itemCount++;
    }
    // same for flags
    int addFlag(const string& name) {
        if (flagCount >= MAX_FLAGS) { cerr << "story error: too many flags\n"; return -1; }
        flagNames[flagCount] = name;
        return flagCount++;
    }
    void setStart(int id) { startID = id; }

    bool addScene(int id, const string& title, const string& text, bool ending, const string& endName = "") {
        if (indexOf(id) >= 0) return false;          // this ID already exists
        if (count == capacity) {                     // array is full: make it twice as big
            // copy the old pointers into the bigger array, then free the old one
            Scene** bigger = new Scene*[capacity * 2];
            for (int i = 0; i < count; i++) bigger[i] = scenes[i];
            delete[] scenes;
            scenes = bigger;
            capacity = capacity * 2;
        }
        // create the scene on the heap and store its pointer
        scenes[count] = new Scene(id, title, text, ending, endName);
        count++;
        return true;
    }

    // alternative text for a scene
    void setAlt(int sceneID, const string& text, int condType, int condIndex) {
        Scene* s = find(sceneID);
        if (s == NULL) return;
        s->hasAlt = true;
        s->altText = text;
        s->altCond.type = condType;
        s->altCond.index = condIndex;
    }

    // The destination scene does not have to exist yet.
    // (the analyzer reports broken links later)
    ChoiceNode* addChoice(int fromID, const string& text, int destID) {
        // every choice gets the next free ID
        ChoiceNode* node = new ChoiceNode(nextChoiceID, text, destID);
        nextChoiceID++;
        // add it at the END of the source scene's list
        return find(fromID)->append(node);
    }

    int sceneCount() const { return count; }
    int startSceneID() const { return startID; }
    int maxChoiceID() const { return nextChoiceID - 1; }
    Scene* at(int index) const { return scenes[index]; }

    // position of a scene ID inside the array, or -1 (linear search)
    int indexOf(int id) const {
        for (int i = 0; i < count; i++) {
            if (scenes[i]->id == id) return i;
        }
        return -1;
    }
    Scene* find(int id) const {
        // same as indexOf, but returns the scene itself
        int i = indexOf(id);
        if (i < 0) return NULL;
        return scenes[i];
    }
    int itemTotal() const { return itemCount; }
    int flagTotal() const { return flagCount; }
    string itemName(int i) const { return (i < itemCount) ? itemNames[i] : "item"; }
    string flagName(int i) const { return (i < flagCount) ? flagNames[i] : "flag"; }
};


// ============================================================================
// 3. TEXT HELPERS (turn things into text for the screen)
// ============================================================================
string stateText(const StoryGraph& g, const StoryState& s) {
    // builds a line like:  Score: 20 | Items: Brass Key | Flags: none
    string r = "Score: " + intToString(s.score) + " | Items: ";
    // 'any' tells us if a comma is needed before the next name
    bool any = false;
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (s.items[i]) {
            if (any) r += ", ";
            r += g.itemName(i);
            any = true;
        }
    }
    if (!any) r += "none";

    // same thing again for the flags
    r += " | Flags: ";
    any = false;
    for (int i = 0; i < MAX_FLAGS; i++) {
        if (s.flags[i]) {
            if (any) r += ", ";
            r += g.flagName(i);
            any = true;
        }
    }
    if (!any) r += "none";
    return r;
}

// a condition in words, e.g. 'need Brass Key'
string conditionText(const StoryGraph& g, const Rule& c) {
    if (c.type == COND_ITEM)      return "need " + g.itemName(c.index);
    if (c.type == COND_NO_ITEM)   return "only without " + g.itemName(c.index);
    if (c.type == COND_FLAG)      return "requires: " + g.flagName(c.index);
    if (c.type == COND_NO_FLAG)   return "only if NOT: " + g.flagName(c.index);
    if (c.type == COND_MIN_SCORE) return "score at least " + intToString(c.value);
    if (c.type == COND_MAX_SCORE) return "score at most " + intToString(c.value);
    return "";
}

// which conditions of this choice are NOT true right now
string lockedWhy(const StoryGraph& g, const ChoiceNode* c, const StoryState& s) {
    string r = "";
    for (int i = 0; i < c->condCount; i++) {
        if (!conditionHolds(c->conds[i], s)) {
            if (r != "") r += "; ";
            r += conditionText(g, c->conds[i]);
        }
    }
    return r;
}

// the choice text, plus the reason if it is locked
string choiceLine(const StoryGraph& g, const ChoiceNode* c, const StoryState& s) {
    string r = c->text;
    if (!isAvailable(c, s)) r += "   [LOCKED: " + lockedWhy(g, c, s) + "]";
    return r;
}

// title, story text and state of a scene (the console uses this)
string sceneHeader(const StoryGraph& g, const Scene* sc, const StoryState& s) {
    string r = "Scene " + intToString(sc->id) + ": " + sc->title;
    if (sc->isEnding) r += "   [ENDING]";
    r += "\n\n" + sc->textFor(s) + "\n\n" + stateText(g, s) + "\n";
    if (sc->isEnding)
        r += "\n*** THE END: " + sc->endingName + " ***   Final score: " + intToString(s.score) + "\n";
    return r;
}


// ============================================================================
// 4. HISTORY STACK  (undo / rewind)
// ============================================================================
// Each node remembers one step: the scene we were in, the choice we took, and a
// full copy of the state BEFORE that choice.
struct HistoryNode {
    int sceneBefore;
    int choiceID;
    StoryState stateBefore;
    HistoryNode* next;               // the node that was pushed before this one
    HistoryNode() : sceneBefore(0), choiceID(0), next(NULL) {}
};

// A stack built from linked nodes. top is the newest decision, so push and pop both work at the top (LIFO).
class HistoryStack {
private:
    HistoryNode* top;
    int count;
    HistoryStack(const HistoryStack&);
    HistoryStack& operator=(const HistoryStack&);
public:
    // empty stack: top is NULL
    HistoryStack() : top(NULL), count(0) {}
    ~HistoryStack() { clear(); }

    bool isEmpty() const { return top == NULL; }
    int size() const { return count; }

    // push: make a node, point it at the old top, then make it the new top
    void push(int sceneBefore, int choiceID, const StoryState& state) {
        HistoryNode* node = new HistoryNode();
        node->sceneBefore = sceneBefore;
        node->choiceID = choiceID;
        node->stateBefore = state;
        node->next = top;            // new node points to the old top
        top = node;                  // and becomes the new top
        count++;
    }

    // pop: hand back the saved data of the top node, move top down and delete the old node
    bool pop(int& sceneBefore, int& choiceID, StoryState& state) {
        if (top == NULL) return false;
        HistoryNode* old = top;
        sceneBefore = old->sceneBefore;
        choiceID = old->choiceID;
        state = old->stateBefore;
        top = old->next;             // move top down, then delete the old one
        delete old;
        count--;
        return true;
    }

    // pop until nothing is left (this frees every node)
    void clear() {
        int a, b;
        StoryState s;
        while (pop(a, b, s)) { }
    }

    // text of the whole history, oldest step first
    string text(const StoryGraph& g) const {
        string out = "";
        int step = count;
        for (const HistoryNode* n = top; n != NULL; n = n->next) {
            const Scene* sc = g.find(n->sceneBefore);
            string line = intToString(step) + ". [" + intToString(n->sceneBefore) + "] ";
            if (sc != NULL) {
                line += sc->title;
                const ChoiceNode* c = sc->choiceByID(n->choiceID);
                if (c != NULL) line += "  -> \"" + c->text + "\"";
            }
            out = line + "\n" + out;       // put the older line in FRONT
            step--;
        }
        return out;
    }

    // copies the choice IDs into an array, oldest first (used for replay)
    int copyChoices(int* out, int maxCount) const {
        if (count > maxCount) return -1;
        const HistoryNode* n = top;
        for (int i = count - 1; i >= 0; i--) {
            out[i] = n->choiceID;
            n = n->next;
        }
        return count;
    }
};


// ============================================================================
// 5. QUEUE (for BFS) AND STATE SET (hash table)
// ============================================================================

// One BFS point: "we are in scene X with this state".
struct SearchNode {
    int sceneID;
    StoryState state;
    SearchNode* parent;              // where we came from (to rebuild the path)
    int viaChoice;                   // the choice we used to get here
    int depth;                       // how many choices so far
    SearchNode* nextInList;          // links ALL created nodes so we can delete them at the end
    SearchNode() : sceneID(0), parent(NULL), viaChoice(0), depth(0), nextInList(NULL) {}
};

// creates a node and adds it to the "all nodes" list
SearchNode* makeNode(int sceneID, const StoryState& state, SearchNode* parent, int via, int depth, SearchNode*& allNodes) {
    SearchNode* n = new SearchNode();
    n->sceneID = sceneID;
    n->state = state;
    n->parent = parent;
    n->viaChoice = via;
    n->depth = depth;
    n->nextInList = allNodes;
    allNodes = n;
    return n;
}

// delete every node that makeNode() created
void freeAllNodes(SearchNode*& allNodes) {
    while (allNodes != NULL) {
        SearchNode* nextNode = allNodes->nextInList;
        delete allNodes;
        allNodes = nextNode;
    }
}

// one link of the queue; it only points to a SearchNode
struct QueueNode {
    SearchNode* data;
    QueueNode* next;
};

// Queue: first in, first out. We add at the rear and remove from the front.
class SearchQueue {
private:
    QueueNode* front;
    QueueNode* rear;
    SearchQueue(const SearchQueue&);
    SearchQueue& operator=(const SearchQueue&);
public:
    SearchQueue() : front(NULL), rear(NULL) {}
    ~SearchQueue() { while (!isEmpty()) dequeue(); }   // only deletes queue nodes, not the SearchNodes

    bool isEmpty() const { return front == NULL; }

    // enqueue: add a new link at the rear
    void enqueue(SearchNode* item) {
        QueueNode* n = new QueueNode;
        n->data = item;
        n->next = NULL;
        if (rear == NULL) {          // queue was empty
            front = n;
            rear = n;
        } else {
            rear->next = n;
            rear = n;
        }
    }

    // dequeue: remove the link at the front and return its data (NULL if the queue is empty)
    SearchNode* dequeue() {
        if (front == NULL) return NULL;
        QueueNode* old = front;
        SearchNode* item = old->data;
        front = old->next;
        if (front == NULL) rear = NULL;
        delete old;
        return item;
    }
};

// "Visited" means the PAIR (scene, state): same scene with a different
// score or items is a different situation.
struct StateNode {
    int sceneID;
    StoryState state;
    unsigned int value;              // extra number (the locks analysis stores a mask here)
    StateNode* next;                 // next node in the same bucket (chaining)
};

// Hash table with chaining: the (scene, state) pair becomes a bucket number, and pairs that land in the same bucket are linked together.
class StateSet {
private:
    StateNode* buckets[HASH_BUCKETS];
    int count;
    StateSet(const StateSet&);
    StateSet& operator=(const StateSet&);

    // mix scene and state into one number, then take the remainder to get a bucket
    int bucketOf(int sceneID, const StoryState& s) const {
        unsigned int h = s.hashValue() * 31 + (unsigned int)sceneID;
        return (int)(h % HASH_BUCKETS);
    }
public:
    // all buckets start empty
    StateSet() {
        count = 0;
        for (int i = 0; i < HASH_BUCKETS; i++) buckets[i] = NULL;
    }
    // delete the chain of every bucket
    ~StateSet() {
        for (int i = 0; i < HASH_BUCKETS; i++) {
            while (buckets[i] != NULL) {
                StateNode* nextNode = buckets[i]->next;
                delete buckets[i];
                buckets[i] = nextNode;
            }
        }
    }

    int size() const { return count; }

    // only the one bucket where this pair would be stored has to be searched
    StateNode* find(int sceneID, const StoryState& s) const {
        for (StateNode* n = buckets[bucketOf(sceneID, s)]; n != NULL; n = n->next) {
            if (n->sceneID == sceneID && n->state.equals(s)) return n;
        }
        return NULL;
    }

    // returns true only if the pair was NEW
    bool insert(int sceneID, const StoryState& s) {
        if (find(sceneID, s) != NULL) return false;
        int b = bucketOf(sceneID, s);
        StateNode* n = new StateNode;
        n->sceneID = sceneID;
        n->state = s;
        n->value = 0;
        n->next = buckets[b];        // add at the front of the bucket
        buckets[b] = n;
        count++;
        return true;
    }
};


// ============================================================================
// 6. PLAY MODE
// ============================================================================
// Play mode: remembers the current scene, the current state and the history stack used for undo.
class StoryPlayer {
private:
    const StoryGraph* graph;         // borrowed, not owned
    int sceneID;
    StoryState state;
    HistoryStack history;            // owned
    bool started;
    StoryPlayer(const StoryPlayer&);
    StoryPlayer& operator=(const StoryPlayer&);
public:
    StoryPlayer(const StoryGraph* g) : graph(g), sceneID(-1), started(false) {}

    // switch to another graph (or NULL) and forget everything
    void attach(const StoryGraph* g) {
        graph = g;
        history.clear();
        state.reset();
        sceneID = -1;
        started = false;
    }

    // go to the start scene with an empty state and an empty history
    bool start() {
        if (graph == NULL) return false;
        if (graph->find(graph->startSceneID()) == NULL) return false;
        history.clear();
        state.reset();
        sceneID = graph->startSceneID();
        started = true;
        return true;
    }

    bool isStarted() const { return started; }
    int steps() const { return history.size(); }
    int currentSceneID() const { return sceneID; }
    const StoryState& currentState() const { return state; }
    // history as text (empty if no story is attached)
    string historyText() const {
        if (graph == NULL) return "";
        return history.text(*graph);
    }
    int choiceSequence(int* out, int maxCount) const { return history.copyChoices(out, maxCount); }

    const Scene* currentScene() const {
        if (!started || graph == NULL) return NULL;
        return graph->find(sceneID);
    }

    // position starts at 1 (menu number)
    int choose(int position) {
        const Scene* sc = currentScene();
        if (sc == NULL) return CHOOSE_NOT_STARTED;
        if (sc->isEnding) return CHOOSE_AT_ENDING;
        // check everything first, so a wrong click never changes the game
        ChoiceNode* c = sc->choiceAt(position);
        if (c == NULL) return CHOOSE_BAD_NUMBER;
        if (!isAvailable(c, state)) return CHOOSE_LOCKED;
        if (graph->find(c->dest) == NULL) return CHOOSE_BROKEN_LINK;

        history.push(sceneID, c->id, state);   // 1. save the state BEFORE the change
        applyChoice(c, state);                 // 2. change the state
        sceneID = c->dest;                     // 3. move to the next scene
        return CHOOSE_OK;
    }

    // go back one step (scene AND state come back)
    bool undo() {
        int oldScene, oldChoice;
        StoryState before;
        if (!history.pop(oldScene, oldChoice, before)) return false;
        sceneID = oldScene;
        state = before;
        return true;
    }

    // keep only the first "keep" decisions
    bool rewindTo(int keep) {
        if (!started || keep < 0 || keep > history.size()) return false;
        // undo again and again until only 'keep' decisions are left
        while (history.size() > keep) undo();
        return true;
    }
};


// ============================================================================
// 7. ANALYZER  (DFS, BFS, backtracking)
// ============================================================================

// Things one DFS run remembers.
struct ExploreContext {
    StateSet seen;                   // situations (scene+state) already explored
    bool* sceneSeen;                 // optional: which scenes were entered
    bool* stuck;                     // optional: which scenes had no available choice
    unsigned int endingMask;         // every ending has its own bit; a bit is 1 if that ending was found
    int visited;                     // how many situations were explored
    ExploreContext() : sceneSeen(NULL), stuck(NULL), endingMask(0), visited(0) {}
};

// The analyzer only READS the graph. It never changes the story or the player's game.
class StoryAnalyzer {
private:
    const StoryGraph* g;             // borrowed, read only
    unsigned int* endingBit;         // for each scene index: its own bit if it is an ending, else 0
    int endingScene[MAX_ENDINGS];    // ending number -> scene index
    int endingCount;
    StoryAnalyzer(const StoryAnalyzer&);
    StoryAnalyzer& operator=(const StoryAnalyzer&);

    // Simple DFS that only follows the arrows (conditions are ignored).
    void markReachable(int idx, bool* seen) const {
        // mark this scene, then visit every scene it points to that is not marked yet
        seen[idx] = true;
        for (ChoiceNode* c = g->at(idx)->head; c != NULL; c = c->next) {
            int j = g->indexOf(c->dest);
            if (j >= 0 && !seen[j]) markReachable(j, seen);
        }
    }

    // DFS with 3 colours to find loops.
    //   0 = not visited yet, 1 = on the CURRENT path, 2 = completely finished
    // An arrow to a colour-1 scene is a loop.
    // An arrow to a colour-2 scene is just two branches meeting (NOT a loop).
    void cycleDFS(int idx, int* color, int* path, int depth, string& out, int& loops) const {
        // this scene is now on the current path
        color[idx] = 1;
        path[depth] = idx;
        for (ChoiceNode* c = g->at(idx)->head; c != NULL; c = c->next) {
            int j = g->indexOf(c->dest);
            if (j < 0) continue;

            // if an earlier choice already goes to the same scene, skip this one
            bool duplicate = false;
            for (ChoiceNode* q = g->at(idx)->head; q != c; q = q->next) {
                if (q->dest == c->dest) duplicate = true;
            }
            if (duplicate) continue;

            if (color[j] == 1) {
                loops++;
                int p = depth;                       // find where the loop starts on the path
                while (path[p] != j) p--;
                out += "   loop: ";
                for (; p <= depth; p++) out += intToString(g->at(path[p])->id) + " -> ";
                out += intToString(g->at(j)->id) + "\n";
            }
            else if (color[j] == 0) {
                cycleDFS(j, color, path, depth + 1, out, loops);
            }
        }
        // done with this scene: take it off the current path
        color[idx] = 2;
    }

    // Recursive DFS with BACKTRACKING over (scene, state).
    //   CHOOSE : saved = state; applyChoice(...)
    //   EXPLORE: call explore() again
    //   UNDO   : state = saved      (everything is restored)
    // The StateSet makes sure we stop even if the story has loops.
    void explore(int sceneID, StoryState& state, ExploreContext& ctx) const {
        if (!ctx.seen.insert(sceneID, state)) return;    // exactly this situation was already explored
        ctx.visited++;

        int idx = g->indexOf(sceneID);
        if (idx < 0) return;
        const Scene* sc = g->at(idx);
        if (ctx.sceneSeen != NULL) ctx.sceneSeen[idx] = true;

        if (sc->isEnding) {
            ctx.endingMask = ctx.endingMask | endingBit[idx];
            return;
        }

        // try every choice that is available in this state
        bool anyChoice = false;
        for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
            if (!isAvailable(c, state)) continue;
            if (g->indexOf(c->dest) < 0) continue;
            anyChoice = true;

            StoryState saved = state;        // remember
            applyChoice(c, state);           // CHOOSE
            explore(c->dest, state, ctx);    // EXPLORE
            state = saved;                   // UNDO
        }
        if (!anyChoice && ctx.stuck != NULL) ctx.stuck[idx] = true;
    }

    // BFS over (scene, state). Returns the first node that is in scene targetID, or NULL.
    SearchNode* bfs(int targetID, SearchNode*& allNodes, int& explored) const {
        explored = 0;
        if (g->indexOf(g->startSceneID()) < 0) return NULL;

        // 'visited' stops us from queueing the same situation twice
        StateSet visited;
        SearchQueue queue;
        StoryState startState;

        // the first node is the start scene with an empty state
        SearchNode* root = makeNode(g->startSceneID(), startState, NULL, 0, 0, allNodes);
        visited.insert(root->sceneID, startState);
        queue.enqueue(root);

        // take the OLDEST node and add its new neighbours at the back, so routes with fewer choices are found first
        while (!queue.isEmpty()) {
            SearchNode* cur = queue.dequeue();
            explored++;
            if (cur->sceneID == targetID) return cur;

            const Scene* sc = g->find(cur->sceneID);
            if (sc->isEnding) continue;

            for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
                if (!isAvailable(c, cur->state)) continue;
                if (g->indexOf(c->dest) < 0) continue;
                StoryState nextState = cur->state;
                applyChoice(c, nextState);
                if (visited.insert(c->dest, nextState)) {      // only new situations go in the queue
                    queue.enqueue(makeNode(c->dest, nextState, cur, c->id, cur->depth + 1, allNodes));
                }
            }
        }
        return NULL;
    }

    // Prints the decision tree with DFS + backtracking.
    void treeDFS(int sceneID, StoryState& state, int depth, int maxDepth, StoryState* pathStates,
                 int* pathScenes, int& lines, string& out) const {
        if (lines >= 120) return;
        pathScenes[depth] = sceneID;
        pathStates[depth] = state;

        const Scene* sc = g->find(sceneID);
        // indent by depth so the tree is easy to read
        string pad(depth * 4, ' ');
        out += pad + "[Scene " + intToString(sceneID) + "] " + sc->title;
        if (sc->isEnding) {
            out += "   ** ENDING: " + sc->endingName + " **\n";
            lines++;
            return;
        }
        out += "\n";
        lines++;
        if (depth >= maxDepth) {
            out += pad + "  ...\n";
            lines++;
            return;
        }

        for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
            out += pad + "  (c" + intToString(c->id) + ") " + c->text;
            if (!isAvailable(c, state)) {
                out += "   [locked: " + lockedWhy(*g, c, state) + "]\n";
                lines++;
                continue;
            }
            if (g->indexOf(c->dest) < 0) {
                out += "   [BROKEN LINK]\n";
                lines++;
                continue;
            }

            StoryState saved = state;        // remember
            applyChoice(c, state);           // CHOOSE

            // same scene AND same state already on this path = a loop
            bool loop = false;
            for (int i = 0; i <= depth; i++) {
                if (pathScenes[i] == c->dest && pathStates[i].equals(state)) loop = true;
            }
            if (loop) {
                out += "   (loops back)\n";
                lines++;
            } else {
                out += "\n";
                lines++;
                treeDFS(c->dest, state, depth + 1, maxDepth, pathStates, pathScenes, lines, out);   // EXPLORE
            }
            state = saved;                   // UNDO
        }
    }

    // names of all endings whose bit is set in the mask
    string endingNames(unsigned int mask) const {
        string r = "";
        for (int i = 0; i < endingCount; i++) {
            if (mask & (1u << i)) {
                const Scene* sc = g->at(endingScene[i]);
                r += "   - Scene " + intToString(sc->id) + ": " + sc->endingName + "\n";
            }
        }
        if (r == "") r = "   (none)\n";
        return r;
    }

public:
    // give every ending its own bit, so a whole set of endings fits in one unsigned int
    StoryAnalyzer(const StoryGraph* graph) {
        g = graph;
        endingCount = 0;
        int n = g->sceneCount();
        endingBit = new unsigned int[n > 0 ? n : 1];
        for (int i = 0; i < n; i++) {
            endingBit[i] = 0;
            if (g->at(i)->isEnding && endingCount < MAX_ENDINGS) {
                endingBit[i] = 1u << endingCount;     // give this ending its own bit
                endingScene[endingCount] = i;
                endingCount++;
            }
        }
    }
    ~StoryAnalyzer() { delete[] endingBit; }

    // ---------- validation report ----------
    string validate() const {
        int n = g->sceneCount();
        // report 1: scenes with no choices, and choices that point to a scene that does not exist
        string out = "VALIDATION REPORT\n\n1) Broken links / dead ends\n";
        bool any = false;

        for (int i = 0; i < n; i++) {
            const Scene* sc = g->at(i);
            if (!sc->isEnding && sc->choiceCount == 0) {
                out += "   scene " + intToString(sc->id) + " (" + sc->title + ") has NO choices and is not an ending\n";
                any = true;
            }
            for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
                if (g->indexOf(c->dest) < 0) {
                    out += "   choice c" + intToString(c->id) + " in scene " + intToString(sc->id) +
                           " points to missing scene " + intToString(c->dest) + "\n";
                    any = true;
                }
            }
        }
        if (!any) out += "   none\n";

        bool* structural = new bool[n + 1];      // reachable if we only follow arrows
        bool* seen = new bool[n + 1];            // really reachable (conditions respected)
        bool* stuck = new bool[n + 1];
        for (int i = 0; i < n; i++) { structural[i] = false; seen[i] = false; stuck[i] = false; }

        // two reachability checks from the start scene: arrows only, and arrows + conditions
        int start = g->indexOf(g->startSceneID());
        int states = 0;
        if (start >= 0) {
            markReachable(start, structural);
            ExploreContext ctx;
            ctx.sceneSeen = seen;
            ctx.stuck = stuck;
            StoryState startState;
            explore(g->startSceneID(), startState, ctx);
            states = ctx.visited;
        }

        // report 2: scenes that no arrow leads to
        out += "\n2) Scenes with no route from the start (arrows only)\n";
        any = false;
        for (int i = 0; i < n; i++) {
            if (!structural[i]) {
                out += "   scene " + intToString(g->at(i)->id) + " (" + g->at(i)->title + ")\n";
                any = true;
            }
        }
        if (!any) out += "   none\n";

        // report 3: linked in the graph, but the conditions can never be met
        out += "\n3) Scenes with an arrow to them, but impossible to enter (conditions can never be met)\n";
        any = false;
        for (int i = 0; i < n; i++) {
            if (structural[i] && !seen[i]) {
                out += "   scene " + intToString(g->at(i)->id) + " (" + g->at(i)->title + ")\n";
                any = true;
            }
        }
        if (!any) out += "   none\n";

        // report 4: scenes where some reachable state has no available choice
        out += "\n4) Scenes where the player can get STUCK (no available choice)\n";
        any = false;
        for (int i = 0; i < n; i++) {
            if (stuck[i]) {
                out += "   scene " + intToString(g->at(i)->id) + " (" + g->at(i)->title + ")\n";
                any = true;
            }
        }
        if (!any) out += "   none\n";

        // report 5: loops found with the 3-colour DFS
        out += "\n5) Loops (hubs you can return to are normal, but check for accidental ones)\n";
        int loops = 0;
        if (start >= 0) {
            int* color = new int[n];
            int* path = new int[n + 1];
            for (int i = 0; i < n; i++) color[i] = 0;
            cycleDFS(start, color, path, 0, out, loops);
            delete[] color;
            delete[] path;
        }
        if (loops == 0) out += "   none\n";

        out += "\n(" + intToString(states) + " different scene+state situations explored)\n";
        delete[] structural;
        delete[] seen;
        delete[] stuck;
        return out;
    }

    // ---------- which endings can be reached from a scene ----------
    string endingsFrom(int sceneID, StoryState state) const {
        ExploreContext ctx;
        explore(sceneID, state, ctx);

        // a mask with one bit for every ending of the story
        unsigned int allEndings = 0;
        for (int i = 0; i < endingCount; i++) allEndings = allEndings | (1u << i);

        string out = "From scene " + intToString(sceneID) + " (" + intToString(ctx.visited) +
                     " situations explored)\n\nReachable endings:\n" + endingNames(ctx.endingMask);
        unsigned int missing = allEndings & ~ctx.endingMask;
        if (missing != 0) out += "\nNOT reachable from here:\n" + endingNames(missing);
        return out;
    }

    // ---------- shortest route (BFS) ----------
    string shortestTo(int targetID) const {
        const Scene* target = g->find(targetID);
        if (target == NULL) return "That scene does not exist.\n";

        SearchNode* allNodes = NULL;
        int explored;
        // BFS finds the route with the fewest choices
        SearchNode* found = bfs(targetID, allNodes, explored);
        string out;

        if (found == NULL) {
            out = "Scene " + intToString(targetID) + " can NOT be reached by any legal sequence of choices (" +
                  intToString(explored) + " situations explored).\n";
        } else {
            int len = found->depth;

            // walk back through the parents and store the path in an array
            SearchNode** chain = new SearchNode*[len + 1];
            SearchNode* cur = found;
            for (int i = len; i >= 0; i--) {
                chain[i] = cur;
                cur = cur->parent;
            }

            out = "Shortest route to scene " + intToString(targetID) + " (" + target->title + "): " +
                  intToString(len) + " choices.  BFS explored " + intToString(explored) +
                  " situations.\n\nStart  " + stateText(*g, chain[0]->state) + "\n";
            for (int i = 1; i <= len; i++) {
                const Scene* from = g->find(chain[i - 1]->sceneID);
                const ChoiceNode* ch = from->choiceByID(chain[i]->viaChoice);
                out += intToString(i) + ". [" + intToString(from->id) + "] " + from->title +
                       "\n     choose c" + intToString(ch->id) + " \"" + ch->text + "\" -> scene " + intToString(ch->dest) +
                       "\n     " + stateText(*g, chain[i]->state) + "\n";
            }
            delete[] chain;
        }
        freeAllNodes(allNodes);
        return out;
    }

    // ---------- choices that lock an ending ----------
    // A choice "locks" an ending E if E could be reached BEFORE taking the choice
    // but can NOT be reached AFTER it. Choices that go straight into an ending
    // are skipped (they end the story, that is obvious).
    string locks() const {
        if (g->indexOf(g->startSceneID()) < 0) return "No start scene.\n";

        SearchNode* allNodes = NULL;
        // 'all' will hold every situation the player can really reach
        StateSet all;

        // PHASE 1: BFS finds every reachable (scene, state) situation
        {
            SearchQueue q;
            StoryState startState;
            all.insert(g->startSceneID(), startState);
            q.enqueue(makeNode(g->startSceneID(), startState, NULL, 0, 0, allNodes));

            while (!q.isEmpty()) {
                SearchNode* cur = q.dequeue();
                const Scene* sc = g->find(cur->sceneID);
                if (sc->isEnding) continue;

                for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
                    if (!isAvailable(c, cur->state)) continue;
                    if (g->indexOf(c->dest) < 0) continue;
                    StoryState nextState = cur->state;
                    applyChoice(c, nextState);
                    if (all.insert(c->dest, nextState)) {
                        if (all.size() > MAX_STATES) {
                            freeAllNodes(allNodes);
                            return "Too many situations (limit " + intToString(MAX_STATES) + "): search stopped.\n";
                        }
                        q.enqueue(makeNode(c->dest, nextState, cur, c->id, cur->depth + 1, allNodes));
                    }
                }
            }
        }

        // PHASE 2: for every situation, find which endings can still be reached
        // (the answer is stored in the "value" of its StateNode)
        for (SearchNode* n = allNodes; n != NULL; n = n->nextInList) {
            int idx = g->indexOf(n->sceneID);
            StateNode* entry = all.find(n->sceneID, n->state);
            if (g->at(idx)->isEnding) {
                entry->value = endingBit[idx];
            } else {
                ExploreContext ctx;
                StoryState temp = n->state;
                explore(n->sceneID, temp, ctx);
                entry->value = ctx.endingMask;
            }
        }

        // PHASE 3: compare "before" and "after" for every available choice.
        // Tables are indexed with  choiceID * columns + endingNumber
        int columns = (endingCount > 0) ? endingCount : 1;
        int cells = (g->maxChoiceID() + 1) * columns;
        int* lockCount = new int[cells];         // in how many situations the choice locks the ending
        int* total = new int[cells];             // in how many situations the ending was reachable before
        StoryState* example = new StoryState[cells];
        for (int i = 0; i < cells; i++) { lockCount[i] = 0; total[i] = 0; }

        for (SearchNode* n = allNodes; n != NULL; n = n->nextInList) {
            const Scene* sc = g->find(n->sceneID);
            if (sc->isEnding) continue;
            unsigned int before = all.find(n->sceneID, n->state)->value;

            for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
                const Scene* dest = g->find(c->dest);
                if (!isAvailable(c, n->state)) continue;
                if (dest == NULL || dest->isEnding) continue;

                StoryState after = n->state;
                applyChoice(c, after);
                unsigned int afterMask = all.find(c->dest, after)->value;

                for (int e = 0; e < endingCount; e++) {
                    if (!(before & (1u << e))) continue;      // was not reachable before, ignore
                    int cell = c->id * columns + e;
                    total[cell]++;
                    if (!(afterMask & (1u << e))) {           // reachable before, NOT after = locked
                        if (lockCount[cell] == 0) example[cell] = n->state;
                        lockCount[cell]++;
                    }
                }
            }
        }

        string out = "ENDING-LOCKING CHOICES  (" + intToString(all.size()) + " situations checked)\n";
        int pairs = 0;
        for (int i = 0; i < g->sceneCount(); i++) {
            for (ChoiceNode* c = g->at(i)->head; c != NULL; c = c->next) {
                for (int e = 0; e < endingCount; e++) {
                    int cell = c->id * columns + e;
                    if (lockCount[cell] == 0) continue;
                    pairs++;
                    out += "\nc" + intToString(c->id) + " \"" + c->text + "\" (scene " + intToString(g->at(i)->id) + ")\n";
                    out += "   locks ending \"" + g->at(endingScene[e])->endingName + "\" in " +
                           intToString(lockCount[cell]) + " of " + intToString(total[cell]) + " situations";
                    if (lockCount[cell] == total[cell]) out += " (ALWAYS)";
                    out += "\n   e.g. when: " + stateText(*g, example[cell]) + "\n";
                }
            }
        }
        if (pairs == 0) out += "\nNo choice permanently removes an ending.\n";

        delete[] lockCount;
        delete[] total;
        delete[] example;
        freeAllNodes(allNodes);
        return out;
    }

    // ---------- decision tree of a small part of the story ----------
    string tree(int sceneID, StoryState state, int maxDepth) const {
        if (g->find(sceneID) == NULL) return "That scene does not exist.\n";
        // the tree grows very fast, so the depth is limited
        if (maxDepth > 6) maxDepth = 6;

        StoryState pathStates[8];
        int pathScenes[8];
        int lines = 0;
        string out = "DECISION TREE from scene " + intToString(sceneID) + " (depth " + intToString(maxDepth) + ")\n\n";
        treeDFS(sceneID, state, 0, maxDepth, pathStates, pathScenes, lines, out);
        if (lines >= 120) out += "... output stopped after 120 lines\n";
        return out;
    }

    // ---------- replay a list of choice IDs from the start ----------
    string replay(const int* ids, int n) const {
        if (g->indexOf(g->startSceneID()) < 0) return "No start scene.\n";

        StoryState state;
        int sceneID = g->startSceneID();
        // replay: start from the beginning with an empty state and follow the given choice IDs one by one
        string out = "REPLAY\nStart: scene " + intToString(sceneID) + "\n       " + stateText(*g, state) + "\n";

        for (int i = 0; i < n; i++) {
            const Scene* sc = g->find(sceneID);
            string step = "Step " + intToString(i + 1) + ": ";
            // a step is only valid if the story is not over, the choice exists, and it is not locked
            if (sc->isEnding) return out + step + "the story already ended.\n";

            const ChoiceNode* c = sc->choiceByID(ids[i]);
            if (c == NULL)
                return out + step + "choice c" + intToString(ids[i]) + " does not exist in scene " + intToString(sceneID) + ".\n";
            if (!isAvailable(c, state))
                return out + step + "c" + intToString(c->id) + " is LOCKED here (" + lockedWhy(*g, c, state) + ").\n";
            if (g->find(c->dest) == NULL)
                return out + step + "broken link to scene " + intToString(c->dest) + ".\n";

            applyChoice(c, state);
            sceneID = c->dest;
            out += step + "[" + intToString(sc->id) + "] \"" + c->text + "\" -> scene " + intToString(sceneID) +
                   "\n       " + stateText(*g, state) + "\n";
        }

        const Scene* last = g->find(sceneID);
        out += "Finished in scene " + intToString(sceneID) + " (" + last->title + ")";
        if (last->isEnding) out += "  ** ENDING: " + last->endingName + " **";
        return out + "\n";
    }
};


// ============================================================================
// 8. STORY CONTENT  (only this part is story specific)
// ============================================================================

// Story 1: The Lighthouse (5 endings). The best ending needs the keeper rescued AND a score of 60.
void buildLighthouse(StoryGraph& g) {
    // items and flags: the number we get back is the slot used in the state arrays
    const int KEY = g.addItem("Brass Key");
    const int JOURNAL = g.addItem("Keeper's Journal");
    const int FLARE = g.addItem("Signal Flare");
    const int TRUSTED = g.addFlag("Fisherman trusts you");
    const int DOOR = g.addFlag("Tower door open");
    const int SAVED = g.addFlag("Keeper rescued");
    const int LAMP = g.addFlag("Lamp repaired");

    // the scenes (the last two arguments say if it is an ending, and its name)
    g.addScene(1, "Blackwater Point", "Your boat leaves you on a rain-lashed rock. The lighthouse above is dark; no signal for two nights. The keeper's cottage is to the left, a fisherman mends nets on the pier, and the tower door is ahead.", false);
    g.addScene(2, "The Keeper's Cottage", "A cold kitchen, a half-eaten meal, a bed never slept in. A drawer hangs open and a journal lies under the table.", false);
    g.addScene(3, "The Pier", "An old fisherman studies you. 'Nobody goes up there since the keeper vanished,' he mutters.", false);
    g.addScene(4, "The Fisherman's Tale", "He says only that he saw a light in the cellar window two nights ago.", false);
    g.addScene(5, "The Lighthouse Door", "The door is locked fast. A narrow window beside it is cracked.", false);
    g.addScene(6, "The Spiral Staircase", "Iron steps spiral into the dark. Above: the lamp room. Below: a rattle of chains.", false);
    g.addScene(7, "The Lamp Room", "The great lamp is cold. Its gears are jammed, but you cannot tell with what.", false);
    g.addScene(8, "The Cellar", "In your lantern light the keeper is alive, locked in an iron cage with a brass lock.", false);
    g.addScene(9, "The Lamp Turns", "The gears catch and the beam sweeps the black water. A ship's horn answers.", false);
    g.addScene(10, "Dawn at Blackwater", "You bring the keeper up and signal the mainland. By dawn a boat arrives and the beacon shines again.", true, "Beacon Restored");
    g.addScene(11, "A Long Night", "The lamp burns until sunrise, but you leave haunted by the chains below.", true, "Lone Vigil");
    g.addScene(12, "Onto the Rocks", "Without the beam a supply ship misses the channel. You hear the hull split.", true, "Shipwreck");
    g.addScene(13, "Lost in the Dark", "Your lantern dies. No one will think to look for you here.", true, "Lost in the Dark");
    g.addScene(14, "A Red Star at Sea", "Your flare tears across the sky. Boats find you before dawn, but the mystery stays unsolved.", true, "Flare Rescue");
    g.setStart(1);

    // scenes whose text changes after earlier decisions
    g.setAlt(4, "Grateful for the meal, he lowers his voice: a light in the cellar window two nights ago. Then he holds out an old signal flare.", COND_FLAG, TRUSTED);
    g.setAlt(5, "The tower door stands open, rain blowing across the threshold.", COND_FLAG, DOOR);
    g.setAlt(7, "The journal's diagram shows exactly where the gear train was sabotaged.", COND_ITEM, JOURNAL);
    g.setAlt(8, "The cage hangs open. The keeper leans on you, weak but alive.", COND_FLAG, SAVED);

    // the choices (the edges): ->need... adds a condition, ->give/->add... adds an effect
    g.addChoice(1, "Search the keeper's cottage", 2);
    g.addChoice(1, "Talk to the old fisherman on the pier", 3);
    g.addChoice(1, "Go to the lighthouse door", 5);
    g.addChoice(2, "Take the brass key from the drawer", 1)->needNoItem(KEY)->giveItem(KEY)->addScore(10);
    g.addChoice(2, "Read the keeper's journal", 1)->needNoItem(JOURNAL)->giveItem(JOURNAL)->addScore(5);
    g.addChoice(2, "Step back outside", 1);
    g.addChoice(3, "Share your food with him", 4)->needNoFlag(TRUSTED)->setFlag(TRUSTED)->addScore(10);
    g.addChoice(3, "Demand to know what he saw", 4)->needNoFlag(TRUSTED)->addScore(-10);
    g.addChoice(3, "Ask him about the lighthouse again", 4)->needFlag(TRUSTED);
    g.addChoice(3, "Walk back up the path", 1);
    g.addChoice(4, "Accept his old signal flare", 5)->needFlag(TRUSTED)->needNoItem(FLARE)->giveItem(FLARE)->addScore(5);
    g.addChoice(4, "Thank him and walk to the lighthouse", 5);
    g.addChoice(5, "Unlock the door with the brass key", 6)->needItem(KEY)->needNoFlag(DOOR)->setFlag(DOOR)->addScore(5);
    g.addChoice(5, "Break the window and climb in", 6)->needNoFlag(DOOR)->setFlag(DOOR)->addScore(-15);
    g.addChoice(5, "Go inside", 6)->needFlag(DOOR);
    g.addChoice(5, "Return to the shore", 1);
    g.addChoice(6, "Climb to the lamp room", 7);
    g.addChoice(6, "Follow the chains down to the cellar", 8);
    g.addChoice(6, "Go back to the door", 5);
    g.addChoice(7, "Repair the lamp using the journal's diagram", 9)->needItem(JOURNAL)->needNoFlag(LAMP)->setFlag(LAMP)->addScore(20);
    g.addChoice(7, "Fire the signal flare out to sea", 14)->needItem(FLARE)->takeItem(FLARE)->addScore(10);
    g.addChoice(7, "Smash the jammed lamp in frustration", 12)->addScore(-20);
    g.addChoice(7, "Go back down the stairs", 6);
    g.addChoice(8, "Open the cage with the brass key", 6)->needItem(KEY)->needNoFlag(SAVED)->setFlag(SAVED)->addScore(20);
    g.addChoice(8, "Pry at the cage with your bare hands", 13)->needNoItem(KEY)->addScore(-10);
    g.addChoice(8, "Climb back to the stairs", 6);
    g.addChoice(9, "Go down to search for the keeper", 6);
    g.addChoice(9, "Wait for dawn at the lamp", 11)->needNoFlag(SAVED)->addScore(5);
    g.addChoice(9, "Bring the keeper up and signal the mainland", 10)->needFlag(SAVED)->minScore(60)->addScore(10);
    g.addChoice(9, "Rest with the keeper until dawn", 11)->needFlag(SAVED)->maxScore(59);
}

// Story 2: Deadline Night at FAST (4 endings). Full Marks needs the USB backup AND a score of 50.
void buildDeadline(StoryGraph& g) {
    // items and flags of this story
    const int USB = g.addItem("USB Drive");
    const int CHARGER = g.addItem("Laptop Charger");
    const int CHAI = g.addItem("Cup of Chai");
    const int CODE = g.addFlag("Code compiles");
    const int HELP = g.addFlag("Hamza helping");
    const int SLIDES = g.addFlag("Slides ready");
    const int BACKUP = g.addFlag("Backed up on USB");

    // the scenes
    g.addScene(1, "Hostel Room, 11 PM", "The project demo is at 9 AM. Your laptop is at 5%, the code segfaults, and Instagram is calling.", false);
    g.addScene(2, "Your Backpack", "Under a pile of notes you find a few useful things.", false);
    g.addScene(3, "The CS Lab", "The lab is open until 2 AM. One working socket glows in the corner.", false);
    g.addScene(4, "The Chai Stall", "Hamza from your group is here, loudly arguing about cricket.", false);
    g.addScene(5, "Code Compiles!", "The segfault is dead. Now you need slides.", false);
    g.addScene(6, "Morning, 8 AM", "Sore eyes, one hour left. The lab's old projector only reads USB drives.", false);
    g.addScene(7, "The Demo Room", "The instructor looks up from her coffee. 'Whenever you are ready.'", false);
    g.addScene(8, "Full Marks", "Everything works, the slides land, and the instructor nods.", true, "Full Marks");
    g.addScene(9, "Barely Passed", "The demo works, but your answers wobble. You scrape through.", true, "Barely Passed");
    g.addScene(10, "Projector Crash", "The projector rejects your laptop. The room goes silent.", true, "Projector Crash");
    g.addScene(11, "Blackout", "Your laptop dies at 0%, taking the unsaved code with it.", true, "Blackout");
    g.setStart(1);

    // alternative texts
    g.setAlt(3, "Your code compiles and the lab hums quietly around you.", COND_FLAG, CODE);
    g.setAlt(4, "Hamza waves you over. 'Ready when you are, bro.'", COND_FLAG, HELP);

    // the choices
    g.addChoice(1, "Dig through your backpack", 2);
    g.addChoice(1, "Walk to the CS lab", 3);
    g.addChoice(1, "Visit the chai stall", 4);
    g.addChoice(1, "Scroll Instagram for 'just a minute'", 1)->addScore(-10);
    g.addChoice(2, "Take the laptop charger", 1)->needNoItem(CHARGER)->giveItem(CHARGER)->addScore(5);
    g.addChoice(2, "Take the USB drive", 1)->needNoItem(USB)->giveItem(USB)->addScore(5);
    g.addChoice(2, "Close the bag", 1);
    g.addChoice(3, "Plug in and fix the pointer bug", 5)->needItem(CHARGER)->needNoFlag(CODE)->setFlag(CODE)->addScore(20);
    g.addChoice(3, "Keep working on your slides", 5)->needFlag(CODE);
    g.addChoice(3, "Code on 5% battery", 11)->needNoItem(CHARGER)->addScore(-10);
    g.addChoice(3, "Head back to the hostel", 1);
    g.addChoice(4, "Buy a cup of chai", 1)->needNoItem(CHAI)->giveItem(CHAI)->addScore(5);
    g.addChoice(4, "Ask Hamza to team up", 1)->needNoFlag(HELP)->setFlag(HELP)->addScore(10);
    g.addChoice(4, "Head back", 1);
    g.addChoice(5, "Build the slides with Hamza", 6)->needFlag(HELP)->needNoFlag(SLIDES)->setFlag(SLIDES)->addScore(20);
    g.addChoice(5, "Build the slides alone, fuelled by chai", 6)->needNoFlag(HELP)->needItem(CHAI)->needNoFlag(SLIDES)->setFlag(SLIDES)->addScore(15);
    g.addChoice(5, "Build the slides alone, half asleep", 6)->needNoFlag(HELP)->needNoItem(CHAI)->needNoFlag(SLIDES)->setFlag(SLIDES)->addScore(5);
    g.addChoice(5, "Go back to the lab", 3);
    g.addChoice(6, "Copy the project onto your USB drive", 7)->needItem(USB)->setFlag(BACKUP)->addScore(10);
    g.addChoice(6, "Rush straight to the demo room", 7);
    g.addChoice(6, "Return to the lab for last fixes", 3);
    g.addChoice(7, "Present from the USB with confidence", 8)->needFlag(BACKUP)->minScore(50)->addScore(10);
    g.addChoice(7, "Present from the USB, nervously", 9)->needFlag(BACKUP)->maxScore(49);
    g.addChoice(7, "Plug the laptop straight into the projector", 10)->needNoFlag(BACKUP);
}

// Story 3: The Haveli of Whispers (3 endings). Rescuing the cousin needs the spirit calmed AND a score of 40.
void buildHaveli(StoryGraph& g) {
    // items and flags of this story
    const int LANTERN = g.addItem("Lantern");
    const int MAP = g.addItem("Old Map");
    const int RING = g.addItem("Silver Ring");
    const int SECRET = g.addFlag("Hidden door found");
    const int CALM = g.addFlag("Spirit calmed");

    // the scenes
    g.addScene(1, "The Haveli Gate", "Midnight. Your cousin went into this abandoned haveli three days ago and never came out.", false);
    g.addScene(2, "The Courtyard", "A dry well, a cracked fountain, and a lantern hanging from a post.", false);
    g.addScene(3, "Servants' Quarters", "Rotten beds and one locked-looking trunk.", false);
    g.addScene(4, "The Main Hall", "Total darkness. You hear footsteps above you.", false);
    g.addScene(5, "The Upper Gallery", "A pale spirit weeps beside a chamber door.", false);
    g.addScene(6, "The Hidden Passage", "A narrow passage smelling of old incense. A dusty altar holds a silver ring.", false);
    g.addScene(7, "The Spirit's Chamber", "Your cousin lies bound in the middle of the room. The spirit hovers near.", false);
    g.addScene(8, "Out Before Dawn", "You walk out of the gate with your cousin on your arm.", true, "Cousin Rescued");
    g.addScene(9, "Fled at Dawn", "You escape alone, promising yourself you will come back.", true, "Fled at Dawn");
    g.addScene(10, "Claimed by the Haveli", "The doors slam. The haveli keeps what it has taken.", true, "Claimed by the Haveli");
    g.setStart(1);

    // alternative texts
    g.setAlt(4, "Your lantern shows a portrait whose eyes seem to follow you, and a staircase behind it.", COND_ITEM, LANTERN);
    g.setAlt(7, "The spirit bows its head and lets you pass to your cousin.", COND_FLAG, CALM);

    // the choices
    g.addChoice(1, "Cross the courtyard", 2);
    g.addChoice(1, "Check the servants' quarters", 3);
    g.addChoice(1, "Enter the main hall", 4);
    g.addChoice(1, "Shout your cousin's name", 1)->addScore(-10);
    g.addChoice(1, "Run away from the haveli", 9);
    g.addChoice(2, "Take the lantern from the post", 1)->needNoItem(LANTERN)->giveItem(LANTERN)->addScore(5);
    g.addChoice(2, "Return to the gate", 1);
    g.addChoice(3, "Search the old trunk", 1)->needNoItem(MAP)->giveItem(MAP)->addScore(5);
    g.addChoice(3, "Return to the gate", 1);
    g.addChoice(4, "Climb the stairs by lantern light", 5)->needItem(LANTERN);
    g.addChoice(4, "Feel your way up the dark stairs", 10)->needNoItem(LANTERN);
    g.addChoice(4, "Follow the old map to a hidden door", 6)->needItem(MAP)->needItem(LANTERN)->needNoFlag(SECRET)->setFlag(SECRET)->addScore(10);
    g.addChoice(4, "Step through the hidden door", 6)->needFlag(SECRET);
    g.addChoice(4, "Go back outside", 1);
    g.addChoice(5, "Offer the silver ring to the spirit", 7)->needItem(RING)->needNoFlag(CALM)->setFlag(CALM)->addScore(20);
    g.addChoice(5, "Demand that the spirit leaves", 10)->addScore(-10);
    g.addChoice(5, "Open the chamber door", 7);
    g.addChoice(5, "Go back down", 4);
    g.addChoice(6, "Take the silver ring from the altar", 4)->needNoItem(RING)->giveItem(RING)->addScore(10);
    g.addChoice(6, "Crawl on to the chamber", 7);
    g.addChoice(6, "Return to the hall", 4);
    g.addChoice(7, "Untie your cousin and lead them out", 8)->needFlag(CALM)->minScore(40)->addScore(10);
    g.addChoice(7, "Leave without your cousin", 9)->needFlag(CALM)->maxScore(39);
    g.addChoice(7, "Untie your cousin before the spirit notices", 10)->needNoFlag(CALM)->addScore(-10);
    g.addChoice(7, "Retreat to the gallery", 5);
}

// A story with MISTAKES on purpose, so the analyzer has something to find.
void buildFaulty(StoryGraph& g) {
    // the Golden Idol is never given anywhere, so the vault can never be opened
    const int IDOL = g.addItem("Golden Idol");
    const int BURNED = g.addFlag("Bridge burned");

    g.addScene(1, "Riverside Camp", "A roaring river and a rope bridge.", false);
    g.addScene(2, "The Crossroads", "Several trails and a cliff edge.", false);
    g.addScene(3, "The Sealed Vault", "Opens only for the Golden Idol (which no one can ever get).", false);
    g.addScene(4, "Safe Harbour", "You cross the bridge and find the road home.", true, "Home Safe");
    g.addScene(5, "The Forgotten Attic", "No choice anywhere leads to this scene.", false);
    g.addScene(6, "The Cliff Path", "The path just stops. Nothing more to do.", false);
    g.addScene(7, "The Dark Woods", "Wolves circle.", true, "Eaten by Wolves");
    g.setStart(1);

    g.addChoice(1, "Walk to the crossroads", 2);
    g.addChoice(1, "Burn the rope bridge", 2)->needNoFlag(BURNED)->setFlag(BURNED);
    g.addChoice(1, "Enter the sealed vault", 3)->needItem(IDOL);
    g.addChoice(2, "Cross the rope bridge", 4)->needNoFlag(BURNED);
    g.addChoice(2, "Follow the trail into the woods", 7);
    g.addChoice(2, "Take the cliff path", 6);
    g.addChoice(2, "Crawl into the secret tunnel", 99);        // BROKEN LINK: scene 99 does not exist
    g.addChoice(2, "Go back to camp", 1);
    g.addChoice(3, "Take the treasure", 4);
    g.addChoice(5, "Climb out of the attic", 4);
}

const int STORY_COUNT = 4;
const char* STORY_NAMES[STORY_COUNT] = {
    "The Lighthouse at Blackwater Point",
    "Deadline Night at FAST",
    "The Haveli of Whispers",
    "Faulty Demo Story (for the analyzer)"
};

// builds a new graph for the chosen story (whoever calls this must delete it later)
StoryGraph* createStory(int n) {
    StoryGraph* g = new StoryGraph();
    if (n == 0) buildLighthouse(*g);
    else if (n == 1) buildDeadline(*g);
    else if (n == 2) buildHaveli(*g);
    else buildFaulty(*g);
    return g;
}


// ============================================================================
// 9. CONSOLE VERSION
// ============================================================================
#ifndef GUI

// reads a number. Returns -1 if it is not a number and -2 if the input is closed.
int readInt(const string& prompt) {
    cout << prompt;
    string s;
    if (!getline(cin, s)) return -2;
    while (!s.empty() && (s[s.size() - 1] == '\r' || s[s.size() - 1] == ' ')) s.erase(s.size() - 1);
    if (s.empty() || s.size() > 6) return -1;
    int v = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

// "3 7 12" -> {3, 7, 12}. Returns how many numbers, or -1 if the line is invalid.
int parseList(const string& line, int* out, int maxCount) {
    int n = 0;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == ',')) i++;
        if (i >= line.size()) break;
        int v = 0;
        bool gotDigit = false;
        while (i < line.size() && line[i] >= '0' && line[i] <= '9' && v < 100000) {
            v = v * 10 + (line[i] - '0');
            i++;
            gotDigit = true;
        }
        if (!gotDigit || n >= maxCount) return -1;
        if (i < line.size() && line[i] != ' ' && line[i] != ',') return -1;
        out[n] = v;
        n++;
    }
    return n;
}

// list of all scenes and choice IDs (needed to type a replay by hand)
string storyListing(const StoryGraph& g) {
    string r = "";
    for (int i = 0; i < g.sceneCount(); i++) {
        const Scene* sc = g.at(i);
        r += "[" + intToString(sc->id) + "] " + sc->title;
        if (sc->isEnding) r += "   ** ENDING: " + sc->endingName + " **";
        r += "\n";
        for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
            r += "     c" + intToString(c->id) + " -> [" + intToString(c->dest) + "] " + c->text;
            for (int k = 0; k < c->condCount; k++) {
                r += (k == 0) ? "   {" : "; ";
                r += conditionText(g, c->conds[k]);
                if (k == c->condCount - 1) r += "}";
            }
            r += "\n";
        }
    }
    return r;
}

// game loop of the console version: show the scene, read a command, repeat
void playConsole(StoryGraph& g, StoryPlayer& p, bool fresh) {
    if (fresh || !p.isStarted()) {
        if (!p.start()) { cout << "No valid start scene.\n"; return; }
    }
    bool redraw = true;
    while (true) {
        const Scene* sc = p.currentScene();
        if (redraw) {
            cout << "\n==============================================================\n";
            cout << sceneHeader(g, sc, p.currentState());
            if (!sc->isEnding) {
                cout << "\nWhat do you do?\n";
                int pos = 1;
                for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
                    cout << "  " << pos << ") " << choiceLine(g, c, p.currentState()) << "\n";
                    pos++;
                }
            }
        }
        redraw = true;

        cout << "\n[number] choose   u undo   r rewind   h history   q menu\n> ";
        string in;
        if (!getline(cin, in)) return;
        if (in == "q") return;

        // commands: u = undo, h = history, r = rewind. Anything else must be a choice number.
        if (in == "u") {
            if (!p.undo()) { cout << "Nothing to undo.\n"; redraw = false; }
        }
        else if (in == "h") {
            cout << "\nHistory:\n" << p.historyText();
            redraw = false;
        }
        else if (in == "r") {
            if (p.steps() == 0) { cout << "Already at the start.\n"; redraw = false; continue; }
            cout << "\nHistory:\n" << p.historyText();
            int keep = readInt("Keep how many decisions? (0 = start): ");
            if (keep == -2) return;
            if (keep < 0 || !p.rewindTo(keep)) { cout << "Invalid number.\n"; redraw = false; }
        }
        else {
            // it must be a choice number
            int n = 0;
            bool ok = !in.empty();
            for (size_t i = 0; i < in.size(); i++) {
                if (in[i] < '0' || in[i] > '9' || i > 5) ok = false;
                else n = n * 10 + (in[i] - '0');
            }
            if (!ok) { cout << "Type a choice number, or u / r / h / q.\n"; redraw = false; continue; }

            int result = p.choose(n);
            if (result == CHOOSE_BAD_NUMBER) cout << "No such choice.\n";
            else if (result == CHOOSE_LOCKED) cout << "That choice is locked.\n";
            else if (result == CHOOSE_BROKEN_LINK) cout << "Story data error: that choice leads to a missing scene.\n";
            else if (result == CHOOSE_AT_ENDING) cout << "The story is over. Use u or r.\n";
            if (result != CHOOSE_OK) redraw = false;
        }
    }
}

// analyzer menu: every option calls one function of StoryAnalyzer
void analyzerConsole(StoryGraph& g, StoryPlayer& p) {
    StoryAnalyzer an(&g);
    while (true) {
        cout << "\n===== ANALYZER =====\n"
             << " 1 Validation report   2 Reachable endings from a scene   3 Shortest route to a scene\n"
             << " 4 Ending-locking choices   5 Decision tree   6 Replay choice IDs   7 Replay my last game\n"
             << " 8 List scenes and choice IDs   0 Back\n";
        int o = readInt("Select: ");
        if (o == 0 || o == -2) return;
        if (o < 1 || o > 8) { cout << "Invalid option.\n"; continue; }

        if (o == 1) cout << "\n" << an.validate();
        else if (o == 4) cout << "\n" << an.locks();
        else if (o == 8) cout << "\n" << storyListing(g);
        else if (o == 7) {
            int ids[MAX_REPLAY];
            int n = 0;
            if (p.isStarted()) n = p.choiceSequence(ids, MAX_REPLAY);
            if (n <= 0) cout << "\nPlay some decisions first.\n";
            else cout << "\n" << an.replay(ids, n);
        }
        else if (o == 6) {
            cout << "Choice IDs separated by spaces (see option 8): ";
            string line;
            getline(cin, line);
            int ids[MAX_REPLAY];
            int n = parseList(line, ids, MAX_REPLAY);
            if (n <= 0) cout << "Invalid or empty list.\n";
            else cout << "\n" << an.replay(ids, n);
        }
        else {
            // options 2, 3 and 5 need a scene ID
            int id = readInt("Scene ID: ");
            if (id < 0 || g.find(id) == NULL) { cout << "No such scene.\n"; continue; }

            if (o == 3) cout << "\n" << an.shortestTo(id);
            else {
                StoryState s;                  // empty state by default
                if (p.isStarted()) {
                    cout << "Use your current game state? (y/n): ";
                    string answer;
                    getline(cin, answer);
                    if (answer == "y") s = p.currentState();
                }
                if (o == 2) cout << "\n" << an.endingsFrom(id, s);
                else cout << "\n" << an.tree(id, s, 3);
            }
        }
    }
}

// main menu of the console version. The graph is created here and deleted before the program ends.
int main() {
    StoryGraph* g = createStory(0);
    StoryPlayer player(g);
    cout << "INTERACTIVE STORY PATH EXPLORER\n";

    while (true) {
        cout << "\n===== MAIN MENU =====\n 1 Choose story   2 Play (new game)   3 Play (continue)   4 Analyzer   0 Exit\n";
        int o = readInt("Select: ");
        if (o == 0 || o == -2) break;

        if (o == 1) {
            for (int i = 0; i < STORY_COUNT; i++) cout << " " << i + 1 << ") " << STORY_NAMES[i] << "\n";
            int s = readInt("Story: ");
            if (s < 1 || s > STORY_COUNT) { cout << "Invalid story.\n"; continue; }
            player.attach(NULL);       // the player must forget the old graph BEFORE we delete it
            delete g;
            g = createStory(s - 1);
            player.attach(g);
        }
        else if (o == 2) playConsole(*g, player, true);
        else if (o == 3) {
            if (player.isStarted()) playConsole(*g, player, false);
            else cout << "No game in progress.\n";
        }
        else if (o == 4) analyzerConsole(*g, player);
        else cout << "Invalid option.\n";
    }

    player.attach(NULL);
    delete g;
    return 0;
}
#endif


// ============================================================================
// 10. WINDOWS GUI  (a small game screen, drawn by hand with GDI)
// ============================================================================
// There are no normal Windows buttons here. Everything is painted by us and
// every clickable thing is stored as a "hit box" (a rectangle + an action).
// When the mouse is clicked we look for the hit box under the mouse.
//
// Three screens:   MENU (pick a story)  ->  GAME  ->  TOOLS (the analyzer)
#ifdef GUI

const int SCREEN_MENU = 0;
const int SCREEN_GAME = 1;
const int SCREEN_TOOLS = 2;

// what a click can do
const int ACT_PLAY = 1;        // arg = story number
const int ACT_CHOOSE = 2;      // arg = choice position (1, 2, 3 ...)
const int ACT_UNDO = 3;
const int ACT_REWIND = 4;      // arg = how many decisions to keep
const int ACT_MENU = 5;
const int ACT_TOOLS = 6;
const int ACT_BACK = 7;        // from the tools back to the game
const int ACT_THEME = 8;
const int ACT_RESTART = 9;
const int ACT_SKIP = 10;       // show the whole scene text at once
const int ACT_VALIDATE = 11;
const int ACT_ENDINGS = 12;
const int ACT_LOCKS = 13;
const int ACT_TREE = 14;
const int ACT_REPLAY = 15;
const int ACT_SHORTEST = 16;   // arg = scene ID of the ending

const int WIN_W = 1000;
const int WIN_H = 720;
const int MAX_HITS = 80;
const int TIMER_ID = 1;
const int ID_OUTPUT = 201;

// font numbers
const int F_SMALL = 0;
const int F_NORMAL = 1;
const int F_BOLD = 2;
const int F_TEXT = 3;          // story text
const int F_BIG = 4;
const int F_TITLE = 5;
const int F_HUGE = 6;
const int F_MONO = 7;
const int FONT_COUNT = 8;

const COLORREF WHITE = RGB(255, 255, 255);
const COLORREF BLACK = RGB(0, 0, 0);

// ----- colours (dark theme is the default) -----
struct Theme {
    COLORREF back, bar, card, cardHover, line, text, dim, accent, good, bad, gold, locked;
};
Theme darkTheme = { RGB(18, 18, 26), RGB(26, 27, 40), RGB(38, 40, 60), RGB(56, 60, 96), RGB(70, 74, 110),
                    RGB(235, 236, 245), RGB(140, 144, 170), RGB(110, 130, 255), RGB(80, 210, 130),
                    RGB(240, 90, 100), RGB(255, 205, 80), RGB(28, 29, 42) };
Theme lightTheme = { RGB(232, 235, 245), RGB(250, 251, 255), RGB(255, 255, 255), RGB(222, 230, 255), RGB(190, 196, 215),
                     RGB(28, 30, 45), RGB(105, 110, 135), RGB(70, 100, 230), RGB(30, 160, 90),
                     RGB(215, 60, 70), RGB(210, 150, 20), RGB(214, 217, 228) };

// colours used for the scene banners and the story cards
COLORREF palette[6] = { RGB(60, 80, 200), RGB(150, 60, 170), RGB(40, 140, 150),
                        RGB(200, 100, 50), RGB(60, 150, 90), RGB(180, 60, 90) };

struct HitBox {
    RECT r;
    int action;
    int arg;
};

struct GuiApp {
    StoryGraph* graph;
    StoryPlayer player;
    int screen;
    int storyIndex;                  // which story is being played
    bool darkMode;
    HFONT fonts[FONT_COUNT];
    HBRUSH panelBrush;               // used for the analyzer text box
    HWND window, output;
    HitBox hits[MAX_HITS];           // everything clickable on the screen right now
    int hitCount;
    int mouseX, mouseY;
    int typed;                       // how many letters of the scene text are visible
    int shownScore;                  // score on the bar (slowly moves to the real score)
    string toast;                    // small popup message ("+10 score  Got Brass Key")
    int toastTicks;
    bool toastGood;
    bool endingFound[STORY_COUNT][MAX_ENDINGS];   // endings the player has seen (per story)
    int endingTotal[STORY_COUNT];
    bool newEnding;

    GuiApp() : player(NULL) {
        graph = NULL;
        screen = SCREEN_MENU;
        storyIndex = 0;
        darkMode = true;
        for (int i = 0; i < FONT_COUNT; i++) fonts[i] = NULL;
        panelBrush = NULL;
        window = NULL;
        output = NULL;
        hitCount = 0;
        mouseX = -1;
        mouseY = -1;
        typed = 0;
        shownScore = 0;
        toastTicks = 0;
        toastGood = true;
        newEnding = false;
        for (int i = 0; i < STORY_COUNT; i++) {
            endingTotal[i] = 0;
            for (int k = 0; k < MAX_ENDINGS; k++) endingFound[i][k] = false;
        }
    }
};
GuiApp* gApp = NULL;        // global, because the window procedure cannot get extra arguments

const Theme& theme() {
    if (gApp->darkMode) return darkTheme;
    return lightTheme;
}

// ----------------------------------------------------------------------------
// small drawing helpers
// ----------------------------------------------------------------------------

// colour between a and b (percent = how much of b, 0..100)
COLORREF mix(COLORREF a, COLORREF b, int percent) {
    int r = GetRValue(a) + (GetRValue(b) - GetRValue(a)) * percent / 100;
    int g = GetGValue(a) + (GetGValue(b) - GetGValue(a)) * percent / 100;
    int bl = GetBValue(a) + (GetBValue(b) - GetBValue(a)) * percent / 100;
    return RGB(r, g, bl);
}

void fillBox(HDC dc, int x, int y, int w, int h, COLORREF color) {
    RECT r;
    r.left = x; r.top = y; r.right = x + w; r.bottom = y + h;
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &r, brush);
    DeleteObject(brush);
}

// top-to-bottom gradient made of thin strips
void gradientBox(HDC dc, int x, int y, int w, int h, COLORREF top, COLORREF bottom) {
    for (int i = 0; i < h; i += 2) {
        int step = h - i;
        if (step > 2) step = 2;
        fillBox(dc, x, y + i, w, step, mix(top, bottom, i * 100 / h));
    }
}

void roundBox(HDC dc, int x, int y, int w, int h, int radius, COLORREF fill, COLORREF border) {
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HBRUSH brush = CreateSolidBrush(fill);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    RoundRect(dc, x, y, x + w, y + h, radius, radius);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

void circle(HDC dc, int cx, int cy, int radius, COLORREF fill, COLORREF border) {
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HBRUSH brush = CreateSolidBrush(fill);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    Ellipse(dc, cx - radius, cy - radius, cx + radius, cy + radius);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

void drawStar(HDC dc, int cx, int cy, int radius, COLORREF fill, COLORREF border) {
    POINT p[10];
    for (int i = 0; i < 10; i++) {
        double angle = -3.14159265 / 2 + i * 3.14159265 / 5;
        int rad = (i % 2 == 0) ? radius : radius * 45 / 100;      // outer and inner points
        p[i].x = cx + (int)(cos(angle) * rad);
        p[i].y = cy + (int)(sin(angle) * rad);
    }
    HPEN pen = CreatePen(PS_SOLID, 2, border);
    HBRUSH brush = CreateSolidBrush(fill);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    Polygon(dc, p, 10);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

void drawText(HDC dc, int font, COLORREF color, const string& s, int x, int y, int w, int h, UINT flags) {
    RECT r;
    r.left = x; r.top = y; r.right = x + w; r.bottom = y + h;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    HGDIOBJ oldFont = SelectObject(dc, gApp->fonts[font]);
    DrawTextA(dc, s.c_str(), -1, &r, flags);
    SelectObject(dc, oldFont);
}

int textWidth(HDC dc, int font, const string& s) {
    HGDIOBJ oldFont = SelectObject(dc, gApp->fonts[font]);
    SIZE size;
    GetTextExtentPoint32A(dc, s.c_str(), (int)s.size(), &size);
    SelectObject(dc, oldFont);
    return size.cx;
}

HFONT makeFont(int size, bool bold, const char* name) {
    return CreateFontA(-size, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, name);
}

// ----------------------------------------------------------------------------
// clickable things
// ----------------------------------------------------------------------------
bool isHover(int x, int y, int w, int h) {
    return gApp->mouseX >= x && gApp->mouseX < x + w && gApp->mouseY >= y && gApp->mouseY < y + h;
}

// remember a rectangle that can be clicked
void addHit(int x, int y, int w, int h, int action, int arg) {
    if (gApp->hitCount >= MAX_HITS) return;
    HitBox& hb = gApp->hits[gApp->hitCount];
    hb.r.left = x; hb.r.top = y; hb.r.right = x + w; hb.r.bottom = y + h;
    hb.action = action;
    hb.arg = arg;
    gApp->hitCount++;
}

// a normal rounded button (it also registers its hit box)
void drawButton(HDC dc, const string& label, int x, int y, int w, int h, int action, int arg, bool primary) {
    const Theme& t = theme();
    bool hover = isHover(x, y, w, h);
    COLORREF fill = primary ? t.accent : t.card;
    if (hover) fill = primary ? mix(t.accent, WHITE, 20) : t.cardHover;
    roundBox(dc, x, y, w, h, 14, fill, primary ? fill : t.line);
    drawText(dc, F_BOLD, primary ? WHITE : t.text, label, x, y, w, h, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    addHit(x, y, w, h, action, arg);
}

// ----------------------------------------------------------------------------
// game helpers (toast, endings, refresh)
// ----------------------------------------------------------------------------
void setToast(const string& text, bool good) {
    gApp->toast = text;
    gApp->toastGood = good;
    gApp->toastTicks = 100;                  // about 3 seconds
}

// tells the player what a choice changed
void makeToast(const StoryState& before, const StoryState& after) {
    GuiApp* a = gApp;
    string t = "";
    int diff = after.score - before.score;
    if (diff != 0) {
        if (diff > 0) t += "+";
        t += intToString(diff) + " score";
    }
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (!before.items[i] && after.items[i]) { if (t != "") t += "    "; t += "Got " + a->graph->itemName(i); }
        if (before.items[i] && !after.items[i]) { if (t != "") t += "    "; t += "Lost " + a->graph->itemName(i); }
    }
    for (int i = 0; i < MAX_FLAGS; i++) {
        if (!before.flags[i] && after.flags[i]) { if (t != "") t += "    "; t += a->graph->flagName(i) + "!"; }
    }
    if (t == "") { a->toastTicks = 0; return; }
    setToast(t, diff >= 0);
}

// which ending is this? (0 = first ending scene of the story, 1 = second ...)
int endingNumber(const StoryGraph& g, int sceneID) {
    int k = 0;
    for (int i = 0; i < g.sceneCount(); i++) {
        if (g.at(i)->isEnding) {
            if (g.at(i)->id == sceneID) return k;
            k++;
        }
    }
    return -1;
}

// called after every move (choose / undo / rewind / new game)
void guiRefresh() {
    GuiApp* a = gApp;
    a->typed = 0;                            // the scene text types itself out again
    a->newEnding = false;
    const Scene* sc = a->player.currentScene();
    if (sc != NULL && sc->isEnding) {
        int k = endingNumber(*a->graph, sc->id);
        if (k >= 0 && !a->endingFound[a->storyIndex][k]) {
            a->endingFound[a->storyIndex][k] = true;
            a->newEnding = true;
        }
    }
}

void setText(HWND box, const string& s) {
    string r = "";
    for (size_t i = 0; i < s.size(); i++) {      // Windows wants \r\n in text boxes
        if (s[i] == '\n') r += "\r\n";
        else r += s[i];
    }
    SetWindowTextA(box, r.c_str());
}

void showScreen(int screen) {
    GuiApp* a = gApp;
    a->screen = screen;
    ShowWindow(a->output, screen == SCREEN_TOOLS ? SW_SHOW : SW_HIDE);
    SetFocus(a->window);
    InvalidateRect(a->window, NULL, FALSE);
}

void startStory(int index) {
    GuiApp* a = gApp;
    a->player.attach(NULL);          // forget the old graph BEFORE deleting it
    delete a->graph;
    a->graph = createStory(index);
    a->player.attach(a->graph);
    a->player.start();
    a->storyIndex = index;
    a->shownScore = 0;
    a->toastTicks = 0;
    setText(a->output, "Pick an analysis above.\n\nThe analyzer checks the whole story, not just the path you played.");
    guiRefresh();
    showScreen(SCREEN_GAME);
}

void guiChoose(int position) {
    GuiApp* a = gApp;
    const Scene* sc = a->player.currentScene();
    if (sc == NULL || sc->isEnding) return;

    // while the text is still typing, a click only shows the full text
    if (a->typed < (int)sc->textFor(a->player.currentState()).size()) { a->typed = 100000; return; }

    StoryState before = a->player.currentState();
    int result = a->player.choose(position);
    if (result == CHOOSE_OK) {
        makeToast(before, a->player.currentState());
        guiRefresh();
    }
    else if (result == CHOOSE_LOCKED) {
        setToast("Locked: " + lockedWhy(*a->graph, sc->choiceAt(position), before), false);
    }
    else if (result == CHOOSE_BROKEN_LINK) {
        setToast("Story data error: this choice leads to a missing scene", false);
    }
}

void toggleTheme() {
    GuiApp* a = gApp;
    a->darkMode = !a->darkMode;
    if (a->panelBrush != NULL) DeleteObject(a->panelBrush);
    a->panelBrush = CreateSolidBrush(theme().card);
    RedrawWindow(a->window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void guiAnalyze(int action, int arg) {
    GuiApp* a = gApp;
    if (a->graph == NULL) return;
    StoryAnalyzer an(a->graph);
    string out = "";
    if (action == ACT_VALIDATE) out = an.validate();
    else if (action == ACT_LOCKS) out = an.locks();
    else if (action == ACT_SHORTEST) out = an.shortestTo(arg);
    else if (action == ACT_ENDINGS) out = an.endingsFrom(a->player.currentSceneID(), a->player.currentState());
    else if (action == ACT_TREE) out = an.tree(a->player.currentSceneID(), a->player.currentState(), 3);
    else if (action == ACT_REPLAY) {
        int ids[MAX_REPLAY];
        int n = a->player.choiceSequence(ids, MAX_REPLAY);
        if (n <= 0) out = "Make some decisions first, then replay them here.";
        else out = an.replay(ids, n);
    }
    setText(a->output, out);
}

void doAction(int action, int arg) {
    GuiApp* a = gApp;
    if (action == ACT_PLAY) startStory(arg);
    else if (action == ACT_CHOOSE) guiChoose(arg);
    else if (action == ACT_UNDO) { if (a->player.undo()) guiRefresh(); }
    else if (action == ACT_REWIND) { a->player.rewindTo(arg); guiRefresh(); }
    else if (action == ACT_MENU) showScreen(SCREEN_MENU);
    else if (action == ACT_TOOLS) showScreen(SCREEN_TOOLS);
    else if (action == ACT_BACK) showScreen(SCREEN_GAME);
    else if (action == ACT_THEME) toggleTheme();
    else if (action == ACT_RESTART) startStory(a->storyIndex);
    else if (action == ACT_SKIP) a->typed = 100000;
    else guiAnalyze(action, arg);
}

// ----------------------------------------------------------------------------
// drawing the screens
// ----------------------------------------------------------------------------

// top bar: menu button, score bar, inventory slots, undo / tools / theme
void drawHud(HDC dc) {
    GuiApp* a = gApp;
    const Theme& t = theme();
    const StoryState& st = a->player.currentState();

    fillBox(dc, 0, 0, WIN_W, 70, t.bar);
    fillBox(dc, 0, 70, WIN_W, 1, t.line);
    drawButton(dc, "Menu", 10, 14, 76, 42, ACT_MENU, 0, false);

    // score bar (green = good, red = bad)
    drawText(dc, F_SMALL, t.dim, "SCORE", 100, 5, 100, 18, DT_LEFT | DT_SINGLELINE);
    roundBox(dc, 100, 26, 240, 30, 14, t.card, t.line);
    if (a->shownScore > 0) {
        int w = 240 * a->shownScore / SCORE_MAX;
        if (w < 16) w = 16;
        COLORREF c;
        if (a->shownScore < 50) c = mix(t.bad, t.gold, a->shownScore * 2);
        else c = mix(t.gold, t.good, (a->shownScore - 50) * 2);
        roundBox(dc, 100, 26, w, 30, 14, c, c);
    }
    drawText(dc, F_BOLD, t.text, intToString(a->shownScore), 348, 26, 40, 30, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // inventory slots (a "?" means you do not have the item yet)
    drawText(dc, F_SMALL, t.dim, "INVENTORY", 392, 5, 100, 18, DT_LEFT | DT_SINGLELINE);
    int n = a->graph->itemTotal();
    if (n > 0) {
        int slotW = 396 / n - 6;
        if (slotW > 130) slotW = 130;
        for (int i = 0; i < n; i++) {
            int x = 392 + i * (slotW + 6);
            bool has = st.items[i];
            roundBox(dc, x, 26, slotW, 30, 10, has ? t.card : t.bar, has ? t.gold : t.line);
            drawText(dc, F_SMALL, has ? t.text : t.dim, has ? a->graph->itemName(i) : "?", x + 6, 26, slotW - 12, 30,
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }

    drawButton(dc, "Undo", 796, 14, 60, 42, ACT_UNDO, 0, false);
    drawButton(dc, "Tools", 862, 14, 60, 42, ACT_TOOLS, 0, false);
    drawButton(dc, "Theme", 928, 14, 62, 42, ACT_THEME, 0, false);
}

// second row: flags that are set (left) and the timeline (right)
void drawFlagsAndTimeline(HDC dc) {
    GuiApp* a = gApp;
    const Theme& t = theme();
    const StoryState& st = a->player.currentState();

    int x = 10;
    for (int i = 0; i < a->graph->flagTotal(); i++) {
        if (!st.flags[i]) continue;
        string name = a->graph->flagName(i);
        int w = textWidth(dc, F_SMALL, name) + 24;
        if (x + w > 590) break;
        roundBox(dc, x, 82, w, 26, 14, t.card, t.accent);
        drawText(dc, F_SMALL, t.text, name, x, 82, w, 26, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        x += w + 8;
    }

    // timeline: one dot per decision. Click a dot to go back to that moment.
    int steps = a->player.steps();
    int count = steps + 1;
    int spacing = 290 / count;
    if (spacing > 28) spacing = 28;
    if (spacing < 4) spacing = 4;
    drawText(dc, F_SMALL, t.dim, "TIMELINE", 600, 85, 90, 20, DT_RIGHT | DT_SINGLELINE);
    int px = 700;
    for (int k = 0; k < count; k++) {
        int cx = px + spacing / 2;
        int cy = 95;
        bool current = (k == steps);
        bool hover = isHover(px, 80, spacing, 30);
        if (k > 0) fillBox(dc, cx - spacing, cy, spacing, 1, t.line);
        int r = current ? 7 : 4;
        if (hover && !current) r = 6;
        COLORREF c = current ? t.accent : (hover ? t.text : t.dim);
        circle(dc, cx, cy, r, c, c);
        if (!current) addHit(px, 80, spacing, 30, ACT_REWIND, k);
        px += spacing;
    }
}

// coloured banner with the scene title
void drawBanner(HDC dc, const Scene* sc) {
    COLORREF c1 = palette[sc->id % 6];
    COLORREF c2 = mix(c1, BLACK, 65);
    gradientBox(dc, 10, 118, 980, 120, c1, c2);

    // a few soft circles as "art" (their place depends on the scene number)
    SaveDC(dc);
    IntersectClipRect(dc, 10, 118, 990, 238);
    for (int i = 0; i < 3; i++) {
        int cx = 150 + ((sc->id * 173 + i * 311) % 760);
        int cy = 130 + ((sc->id * 47 + i * 29) % 90);
        int r = 35 + ((sc->id * 13 + i * 17) % 45);
        COLORREF soft = mix(c1, WHITE, 12 + i * 6);
        circle(dc, cx, cy, r, soft, soft);
    }
    RestoreDC(dc, -1);

    roundBox(dc, 26, 130, 96, 24, 12, mix(c2, BLACK, 30), mix(c1, WHITE, 35));
    drawText(dc, F_SMALL, WHITE, "SCENE " + intToString(sc->id), 26, 130, 96, 24, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    drawText(dc, F_TITLE, WHITE, sc->title, 28, 168, 940, 62, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

// the story text types itself out. Returns true when all text is visible.
bool drawStoryText(HDC dc, const Scene* sc) {
    GuiApp* a = gApp;
    const Theme& t = theme();
    string full = sc->textFor(a->player.currentState());
    int n = a->typed;
    bool done = (n >= (int)full.size());
    if (done) n = (int)full.size();

    roundBox(dc, 10, 248, 980, 140, 18, t.card, t.line);
    drawText(dc, F_TEXT, t.text, full.substr(0, n), 30, 264, 940, 110, DT_LEFT | DT_WORDBREAK);
    if (!done) {
        drawText(dc, F_SMALL, t.dim, "click or press Space to skip", 30, 364, 940, 20, DT_RIGHT | DT_SINGLELINE);
        addHit(10, 248, 980, 140, ACT_SKIP, 0);
    }
    return done;
}

// the choices as big cards (2 columns)
void drawChoices(HDC dc, const Scene* sc) {
    GuiApp* a = gApp;
    const Theme& t = theme();
    const StoryState& st = a->player.currentState();

    drawText(dc, F_SMALL, t.dim, "WHAT DO YOU DO?", 14, 398, 300, 20, DT_LEFT | DT_SINGLELINE);
    int pos = 1;
    for (ChoiceNode* c = sc->head; c != NULL; c = c->next) {
        int x = 10 + ((pos - 1) % 2) * 495;
        int y = 422 + ((pos - 1) / 2) * 70;
        int w = 485;
        int h = 60;
        bool open = isAvailable(c, st);
        bool hover = isHover(x, y, w, h);

        COLORREF fill = t.card;
        COLORREF border = t.line;
        if (!open) fill = t.locked;
        else if (hover) { fill = t.cardHover; border = t.accent; }
        roundBox(dc, x, y, w, h, 16, fill, border);

        circle(dc, x + 32, y + 30, 16, open ? t.accent : t.line, open ? t.accent : t.line);
        drawText(dc, F_BOLD, WHITE, intToString(pos), x + 16, y + 14, 32, 32, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        if (open) {
            drawText(dc, F_NORMAL, t.text, c->text, x + 58, y, w - 70, h, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        } else {
            drawText(dc, F_NORMAL, t.dim, c->text, x + 58, y + 6, w - 70, 28, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            drawText(dc, F_SMALL, t.bad, "LOCKED: " + lockedWhy(*a->graph, c, st), x + 58, y + 34, w - 70, 20,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        addHit(x, y, w, h, ACT_CHOOSE, pos);
        pos++;
    }
}

// row of dots, one per ending of a story (gold = found)
void drawEndingDots(HDC dc, int story, int x, int y, COLORREF emptyColor) {
    GuiApp* a = gApp;
    for (int k = 0; k < a->endingTotal[story]; k++) {
        COLORREF c = a->endingFound[story][k] ? theme().gold : emptyColor;
        circle(dc, x + k * 24, y, 8, c, c);
    }
}

void drawEnding(HDC dc, const Scene* sc) {
    GuiApp* a = gApp;
    const Theme& t = theme();
    int score = a->player.currentState().score;

    roundBox(dc, 10, 120, 980, 550, 22, t.card, t.gold);
    if (a->newEnding) drawText(dc, F_BOLD, t.good, "NEW ENDING UNLOCKED!", 10, 132, 980, 26, DT_CENTER | DT_SINGLELINE);
    drawText(dc, F_HUGE, t.gold, "THE END", 10, 160, 980, 70, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    drawText(dc, F_TITLE, t.text, sc->endingName, 10, 232, 980, 50, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // stars from the score
    int stars = 1;
    if (score >= 30) stars = 2;
    if (score >= 60) stars = 3;
    for (int i = 0; i < 3; i++) {
        if (i < stars) drawStar(dc, 420 + i * 80, 328, 32, t.gold, t.gold);
        else drawStar(dc, 420 + i * 80, 328, 32, t.card, t.line);
    }

    drawText(dc, F_TEXT, t.dim, sc->textFor(a->player.currentState()), 80, 380, 840, 80, DT_CENTER | DT_WORDBREAK);
    drawText(dc, F_BIG, t.text, "Final score: " + intToString(score), 10, 465, 980, 36, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    drawText(dc, F_SMALL, t.dim, "ENDINGS FOUND", 10, 510, 980, 18, DT_CENTER | DT_SINGLELINE);
    int total = a->endingTotal[a->storyIndex];
    drawEndingDots(dc, a->storyIndex, 500 - (total - 1) * 12, 545, t.line);

    drawButton(dc, "Play again", 185, 596, 220, 52, ACT_RESTART, 0, true);
    drawButton(dc, "Undo last choice", 425, 596, 230, 52, ACT_UNDO, 0, false);
    drawButton(dc, "Menu", 675, 596, 140, 52, ACT_MENU, 0, false);
}

void drawGame(HDC dc) {
    GuiApp* a = gApp;
    const Theme& t = theme();
    const Scene* sc = a->player.currentScene();
    if (sc == NULL) return;

    drawHud(dc);
    drawFlagsAndTimeline(dc);
    if (sc->isEnding) {
        drawEnding(dc, sc);
        return;
    }
    drawBanner(dc, sc);
    bool done = drawStoryText(dc, sc);
    if (done) drawChoices(dc, sc);
    drawText(dc, F_SMALL, t.dim, "Click a choice or press 1-6     Space = skip text     Z = undo     Esc = menu",
             10, 692, 980, 20, DT_CENTER | DT_SINGLELINE);
}

void drawMenu(HDC dc) {
    GuiApp* a = gApp;
    const Theme& t = theme();

    drawText(dc, F_HUGE, t.text, "STORY PATH EXPLORER", 0, 30, WIN_W, 70, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    drawText(dc, F_NORMAL, t.dim, "Pick a story. Every choice changes what you can do later.", 0, 105, WIN_W, 30,
             DT_CENTER | DT_SINGLELINE);

    for (int i = 0; i < STORY_COUNT; i++) {
        int x = 50 + (i % 2) * 470;
        int y = 165 + (i / 2) * 210;
        int w = 430;
        int h = 190;
        bool hover = isHover(x, y, w, h);
        COLORREF c1 = palette[(i * 2 + 1) % 6];
        COLORREF c2 = mix(c1, BLACK, 65);

        gradientBox(dc, x, y, w, h, c1, c2);
        if (hover) {                                   // gold frame
            fillBox(dc, x, y, w, 3, t.gold);
            fillBox(dc, x, y + h - 3, w, 3, t.gold);
            fillBox(dc, x, y, 3, h, t.gold);
            fillBox(dc, x + w - 3, y, 3, h, t.gold);
        }
        drawText(dc, F_BIG, WHITE, STORY_NAMES[i], x + 22, y + 20, w - 44, 80, DT_LEFT | DT_WORDBREAK);
        if (i == STORY_COUNT - 1)
            drawText(dc, F_SMALL, t.gold, "ANALYZER DEMO (has mistakes on purpose)", x + 22, y + 100, w - 44, 20, DT_LEFT | DT_SINGLELINE);

        int found = 0;
        for (int k = 0; k < a->endingTotal[i]; k++) if (a->endingFound[i][k]) found++;
        drawText(dc, F_SMALL, WHITE, "ENDINGS FOUND  " + intToString(found) + " / " + intToString(a->endingTotal[i]),
                 x + 22, y + h - 76, 250, 20, DT_LEFT | DT_SINGLELINE);
        drawEndingDots(dc, i, x + 30, y + h - 40, mix(c2, BLACK, 40));
        drawText(dc, F_BOLD, WHITE, "PLAY  >", x + w - 130, y + h - 56, 110, 30, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        addHit(x, y, w, h, ACT_PLAY, i);
    }

    drawText(dc, F_SMALL, t.dim, "Tip: during a game use the number keys, Space and Z", 20, 672, 600, 20, DT_LEFT | DT_SINGLELINE);
    drawButton(dc, "Theme", 880, 664, 110, 40, ACT_THEME, 0, false);
}

void drawTools(HDC dc) {
    GuiApp* a = gApp;
    const Theme& t = theme();

    fillBox(dc, 0, 0, WIN_W, 70, t.bar);
    fillBox(dc, 0, 70, WIN_W, 1, t.line);
    drawButton(dc, "Back", 10, 14, 90, 42, ACT_BACK, 0, false);
    drawText(dc, F_BIG, t.text, "STORY ANALYZER", 120, 14, 500, 42, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    drawButton(dc, "Theme", 880, 14, 110, 42, ACT_THEME, 0, false);

    drawButton(dc, "Validate story", 10, 84, 180, 40, ACT_VALIDATE, 0, true);
    drawButton(dc, "Endings from here", 200, 84, 190, 40, ACT_ENDINGS, 0, false);
    drawButton(dc, "Ending locks", 400, 84, 170, 40, ACT_LOCKS, 0, false);
    drawButton(dc, "Decision tree", 580, 84, 170, 40, ACT_TREE, 0, false);
    drawButton(dc, "Replay my game", 760, 84, 230, 40, ACT_REPLAY, 0, false);

    drawText(dc, F_SMALL, t.dim, "SHORTEST ROUTE TO ENDING:", 12, 132, 300, 18, DT_LEFT | DT_SINGLELINE);
    int k = 0;
    for (int i = 0; i < a->graph->sceneCount() && k < 5; i++) {
        const Scene* sc = a->graph->at(i);
        if (!sc->isEnding) continue;
        drawButton(dc, sc->endingName, 10 + k * 198, 152, 190, 36, ACT_SHORTEST, sc->id, false);
        k++;
    }
}

// the small popup message
void drawToast(HDC dc) {
    GuiApp* a = gApp;
    if (a->toastTicks <= 0 || a->screen != SCREEN_GAME) return;
    int w = textWidth(dc, F_BOLD, a->toast) + 40;
    if (w > 700) w = 700;
    int x = WIN_W - w - 26;
    int y = 126;
    COLORREF fill = mix(a->toastGood ? theme().good : theme().bad, BLACK, 35);
    roundBox(dc, x, y, w, 34, 20, fill, WHITE);
    drawText(dc, F_BOLD, WHITE, a->toast, x, y, w, 34, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

// draws the whole window into dc
void paintAll(HDC dc) {
    GuiApp* a = gApp;
    a->hitCount = 0;                         // hit boxes are collected again while drawing
    fillBox(dc, 0, 0, WIN_W, WIN_H, theme().back);
    if (a->screen == SCREEN_MENU) drawMenu(dc);
    else if (a->screen == SCREEN_TOOLS) drawTools(dc);
    else drawGame(dc);
    drawToast(dc);
}

// ----------------------------------------------------------------------------
// the window procedure
// ----------------------------------------------------------------------------
// which hit box is under the mouse? (-1 = none). Later boxes are on top.
int hitUnder(int x, int y) {
    POINT p;
    p.x = x; p.y = y;
    for (int i = gApp->hitCount - 1; i >= 0; i--) {
        if (PtInRect(&gApp->hits[i].r, p)) return i;
    }
    return -1;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    GuiApp* a = gApp;

    if (msg == WM_CREATE) {
        a->window = hwnd;
        a->fonts[F_SMALL] = makeFont(14, false, "Segoe UI");
        a->fonts[F_NORMAL] = makeFont(18, false, "Segoe UI");
        a->fonts[F_BOLD] = makeFont(18, true, "Segoe UI");
        a->fonts[F_TEXT] = makeFont(22, false, "Segoe UI");
        a->fonts[F_BIG] = makeFont(26, true, "Segoe UI");
        a->fonts[F_TITLE] = makeFont(36, true, "Segoe UI");
        a->fonts[F_HUGE] = makeFont(54, true, "Segoe UI");
        a->fonts[F_MONO] = makeFont(16, false, "Consolas");
        a->panelBrush = CreateSolidBrush(theme().card);

        // the analyzer output is the only normal Windows control (hidden until needed)
        a->output = CreateWindowA("EDIT", "", WS_CHILD | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                  10, 196, 980, 514, hwnd, (HMENU)(INT_PTR)ID_OUTPUT, GetModuleHandleA(NULL), NULL);
        SendMessageA(a->output, WM_SETFONT, (WPARAM)a->fonts[F_MONO], TRUE);

        // how many endings does every story have? (needed for the "endings found" dots)
        for (int i = 0; i < STORY_COUNT; i++) {
            StoryGraph* g = createStory(i);
            for (int s = 0; s < g->sceneCount(); s++) if (g->at(s)->isEnding) a->endingTotal[i]++;
            delete g;
        }
        SetTimer(hwnd, TIMER_ID, 30, NULL);
        return 0;
    }

    if (msg == WM_ERASEBKGND) return 1;          // we paint everything ourselves (no flicker)

    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        HDC mem = CreateCompatibleDC(dc);        // draw off-screen first, then copy (no flicker)
        HBITMAP bmp = CreateCompatibleBitmap(dc, WIN_W, WIN_H);
        HGDIOBJ oldBmp = SelectObject(mem, bmp);
        paintAll(mem);
        BitBlt(dc, 0, 0, WIN_W, WIN_H, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }

    if (msg == WM_TIMER) {                       // runs about 33 times per second
        if (a->typed < 100000) a->typed += 3;    // typewriter
        if (a->shownScore < a->player.currentState().score) a->shownScore++;
        if (a->shownScore > a->player.currentState().score) a->shownScore--;
        if (a->toastTicks > 0) a->toastTicks--;
        if (a->screen != SCREEN_TOOLS) InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    if (msg == WM_MOUSEMOVE) {
        a->mouseX = (short)LOWORD(lParam);
        a->mouseY = (short)HIWORD(lParam);
        return 0;
    }

    if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT) {     // hand cursor over clickable things
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(hwnd, &p);
        SetCursor(LoadCursorA(NULL, hitUnder(p.x, p.y) >= 0 ? IDC_HAND : IDC_ARROW));
        return TRUE;
    }

    if (msg == WM_LBUTTONDOWN) {
        int i = hitUnder((short)LOWORD(lParam), (short)HIWORD(lParam));
        if (i >= 0) {
            doAction(a->hits[i].action, a->hits[i].arg);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }

    if (msg == WM_KEYDOWN) {
        if (a->screen == SCREEN_GAME) {
            if (wParam >= '1' && wParam <= '9') doAction(ACT_CHOOSE, (int)wParam - '0');
            else if (wParam == VK_SPACE || wParam == VK_RETURN) doAction(ACT_SKIP, 0);
            else if (wParam == 'Z' || wParam == VK_BACK) doAction(ACT_UNDO, 0);
            else if (wParam == VK_ESCAPE) doAction(ACT_MENU, 0);
        }
        else if (a->screen == SCREEN_TOOLS && wParam == VK_ESCAPE) doAction(ACT_BACK, 0);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    // colours for the analyzer text box
    if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) {
        SetTextColor((HDC)wParam, theme().text);
        SetBkColor((HDC)wParam, theme().card);
        return (LRESULT)a->panelBrush;
    }

    if (msg == WM_DESTROY) {
        KillTimer(hwnd, TIMER_ID);
        DeleteObject(a->panelBrush);
        for (int i = 0; i < FONT_COUNT; i++) DeleteObject(a->fonts[i]);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int show) {
    WNDCLASSA wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "StoryExplorerWindow";
    RegisterClassA(&wc);

    GuiApp app;
    gApp = &app;

    // we want a drawing area of exactly 1000 x 720
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r;
    r.left = 0; r.top = 0; r.right = WIN_W; r.bottom = WIN_H;
    AdjustWindowRect(&r, style, FALSE);

    HWND hwnd = CreateWindowA("StoryExplorerWindow", "Story Path Explorer", style,
                              CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                              NULL, NULL, hInst, NULL);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }

    app.player.attach(NULL);
    delete app.graph;
    return 0;
}
#endif
