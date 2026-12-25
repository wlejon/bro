// Headless test for bro.a11y
assert(typeof bro.a11y === 'object', 'bro.a11y namespace exists');
if (!bro.a11y.available) {
    skipTest('bro.a11y is compiled out of this build');
} else {
    // 1. Announcements
    assert(typeof bro.a11y.announce === 'function', 'announce is function');
    const announced = bro.a11y.announce('Test announcement', { priority: 'polite' });
    assert(typeof announced === 'boolean', 'announce returns boolean');

    // 2. Tree inspection & live synchronization for dynamically added DOM nodes
    assert(typeof bro.a11y.getRootNode === 'function', 'getRootNode is function');
    const root = bro.a11y.getRootNode();
    assert(root === null || typeof root === 'object', 'getRootNode returns null or object');

    const dynBtn = document.createElement('button');
    dynBtn.textContent = 'Dynamic Action';
    document.body.appendChild(dynBtn);
    const disabledBtn = document.createElement('button');
    disabledBtn.textContent = 'Disabled Action';
    disabledBtn.setAttribute('disabled', '');
    disabledBtn.setAttribute('aria-disabled', 'false');
    document.body.appendChild(disabledBtn);
    flush();

    const foundBtns = bro.a11y.findNodesByName('Dynamic Action');
    assert(Array.isArray(foundBtns) && foundBtns.length === 1,
           'dynamically added button synced into a11y tree');
    assert(foundBtns[0].states.includes('focusable'), 'enabled button is focusable');

    const foundDisabled = bro.a11y.findNodesByName('Disabled Action');
    assert(Array.isArray(foundDisabled) && foundDisabled.length === 1,
           'disabled button synced into a11y tree');
    assert(foundDisabled[0].states.includes('disabled'), 'native disabled beats aria-disabled=false');
    assert(!foundDisabled[0].states.includes('focusable'), 'disabled button is not focusable');

    document.body.removeChild(dynBtn);
    document.body.removeChild(disabledBtn);
    flush();
    assert(bro.a11y.findNodesByName('Dynamic Action').length === 0,
           'removed button pruned from a11y tree');

    // A formula is one node, named by its text.
    const formulas = document.createElement('p');
    formulas.innerHTML = 'Area <math><mfrac><mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow><mn>2</mn></mfrac></math> '
        + '<math><munderover><mo>∑</mo><mrow><mi>i</mi><mo>=</mo><mn>1</mn></mrow><mi>n</mi></munderover><msup><mi>i</mi><mn>2</mn></msup></math> '
        + '<math alttext="one half"><mfrac><mn>1</mn><mn>2</mn></mfrac></math> '
        + '<math><mover><mi>x</mi><mo>^</mo></mover><mo>=</mo><msqrt><mi>y</mi><mo>−</mo><mn>1</mn></msqrt></math>';
    document.body.appendChild(formulas);
    flush();
    for (const name of ['(a + b)/2', '∑_(i = 1)^n i^2', 'one half', 'hat(x) = √(y − 1)'])
        assert(bro.a11y.findNodesByName(name).length === 1, 'a formula is named ' + name);
    document.body.removeChild(formulas);
    flush();

    // 3. Custom roles
    assert(typeof bro.a11y.registerCustomRole === 'function', 'registerCustomRole is function');
    assert(typeof bro.a11y.getCustomRoles === 'function', 'getCustomRoles is function');
    const regOk = bro.a11y.registerCustomRole('customWidget', {
        baseRole: 'button',
        description: 'Custom widget',
    });
    assert(regOk === true, 'registerCustomRole returns true');
    const customRoles = bro.a11y.getCustomRoles();
    assert(Array.isArray(customRoles), 'getCustomRoles returns array');
    assert(customRoles.some(r => r.name === 'customWidget'), 'customWidget in customRoles');
    assert(bro.a11y.hasCustomRole('customWidget') === true, 'hasCustomRole returns true');

    // 4. Events subscription
    let receivedAnnounce = false;
    const handle = bro.a11y.on('announce', (ev) => {
        receivedAnnounce = true;
    });
    assert(typeof handle === 'object' && handle !== null, 'on returns handle');
    assert(typeof handle.remove === 'function', 'handle has remove method');
    handle.remove();

    console.log('test_a11y.js PASSED');
}
