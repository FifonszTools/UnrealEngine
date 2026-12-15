// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
"use strict"

// A path on this server to go to after sign-in, or '/': the rules of sanitizeRedirect (okta-oauth.ts)
function safeRedirect(value) {
	if (!value || !value.startsWith('/') || value.startsWith('//') || value.startsWith('/\\') || /[\x00-\x1f]/.test(value)) {
		return '/'
	}
	return value
}

$(async () => {

	const $ldapForm = $('.login-form .ldap-form');

	const clearError = () => $('#login-error').hide();

	const $nameInput = $('input[name=user]', $ldapForm).on('input', clearError);
	const $passwordInput = $('input[name=password]', $ldapForm).on('input', clearError);

	const $oktaForm = $('.login-form .okta-form');

	// Preserve any hash from the URL so it survives sign-in: the LDAP path adds it back
	// below, and for Okta the page the server lands on does (boilerplate.js).
	// A sign-in that started from here and didn't finish leaves no note behind.
	try {
		sessionStorage.removeItem('robomerge_okta_signin');
		if (window.location.hash) {
			sessionStorage.setItem('robomerge_auth_hash', window.location.hash);
		}
	} catch (e) {
		console.warn('Failed to preserve hash on login page:', e);
	}

	const signInMethod = await $.get('/signInMethod');

	if (signInMethod.okta) {
		$oktaForm.show();
		$('html').show();

		// Inline `onclick=` would trip strict CSPs (script-src without
		// unsafe-inline / unsafe-hashes). Bind here instead.
		$('.okta-signin-button', $oktaForm).on('click', () => {
			const urlParams = new URLSearchParams(window.location.search);
			const redirectAfterLogin = urlParams.has("redirect")
				? decodeURIComponent(urlParams.get("redirect"))
				: '/';
			try {
				sessionStorage.setItem('robomerge_okta_signin', '1');
			} catch (e) {
				console.warn('Failed to note Okta sign-in:', e);
			}
			window.location = '/oktaStart?redirect=' + encodeURIComponent(redirectAfterLogin);
		});
	}

	if (signInMethod.ldap) {
		if (!signInMethod.okta) {
			$('html').show();
		}
		$ldapForm.show();
	}

	$ldapForm.on('submit', () => {
		const $submitButton = $('button', $ldapForm).prop('disabled', true).text('Signing in ...');

		const postData = {
			user: $nameInput.val(),
			password: $passwordInput.val()
		};

		$.post('/dologin', postData)
		.then(() => {
			// win! Server set the auth cookie via Set-Cookie on the response.
			clearError();

			// Check to see if we have a redirect request from the website
			var urlParams = new URLSearchParams(window.location.search);
			var redirectString = "/"
			if (urlParams.has("redirect")) {
				redirectString = safeRedirect(decodeURIComponent(urlParams.get("redirect")))
			}

			// Retrieve preserved hash from sessionStorage
			let preservedHash = '';
			try {
				const hash = sessionStorage.getItem('robomerge_auth_hash');
				if (hash) {
					preservedHash = hash;
					sessionStorage.removeItem('robomerge_auth_hash');
				}
			} catch (e) {
				console.warn('Failed to retrieve preserved hash:', e);
			}

			window.location = window.origin + redirectString + preservedHash

		}, (xhr, status, error) => {
			// bad luck
			$submitButton.prop('disabled', false).text('Sign in');
			$passwordInput.focus();

			$('#login-error')
			.text(error === 'Unauthorized' ? 'Invalid username or password!' : 'Failed to authenticate, please try later')
			.show();
		});

		return false;
	});
});

